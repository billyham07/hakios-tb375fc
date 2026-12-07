/*
 * TB375FC: CPU clocks above LK's fixed steps (user-approved; boot-arg tbdvfs=1, default 0). Included after tb375fc_therm.h.
 * MT6897 cpufreq-hw: MCUPM firmware owns the CPU PLLs and Vproc/Vsram (it raises the voltage before the clock);
 * the kernel only picks an OPP index in CSRAM 0x11bc10 + 0x120*d (d0 = 4x A510, d1 = 3x A715, d2 = A715 cpu7):
 *   +0x00 LUT (MHz [11:0], index 0 = fastest), +0x84 ENABLE, +0x88 PERF_STATE (index), +0x8c HW_STATE.
 *   therm_intf SRAM 0x114210 + 4*d = current clock in kHz (MCUPM-written), used to confirm each step.
 * LK leaves PERF_STATE 9 / 20 / 22 (1300 / 1300 / 1200 MHz), ENABLE 0x301 / 0 / 0.
 * Stepwise: starting at tbdvfs_at (15 s), every tbdvfs_step_s (5 s) each domain moves at most ~300 MHz towards its target
 * (tbdvfs_l / _b / _u MHz, defaults 2000 / 2800 / 2800, never above the LUT top). Each step is confirmed
 * by current-clock readback. tbdvfs_measure=1 additionally runs cycle-count loops on all CPUs (diagnostic load, default off).
 * Throttle: step-wise governor (tb375fc_therm.h t_gov_step, every tbdvfs_gov_s = 4 s): above tbtherm_trip (85 C) and
 * not falling -> every domain tbdvfs_drop (200 MHz) down, two steps at tbtherm_warn (90 C); below trip - tbtherm_hyst
 * (5 C) for tbdvfs_cool_s (15 s) -> one step back up; in between hold.
 * Emergency (t_hook_dvfs), orderly shutdown and tbdvfs_until (default 285 s; 0 in resident mode): PERF_STATE and ENABLE back to LK's values.
 * tbdvfs_stress=<s>: all-CPU load for that many seconds at the final step (temperature / current at full load).
 * Load governor (tbdvfs_gov=1, sysctl kern.tbdvfs_gov 0/1 at run time): once the ramp is done the steps above are a cap
 * (thermal still moves it); every tbdvfs_gov_ms (20 ms) each domain runs at the slowest LUT step >= 1.25 x busiest CPU's
 * busy fraction x current clock (Linux schedutil's rule, Recount idle time per CPU); up at once, down after
 * tbdvfs_gov_down (3) windows. kern.tbdvfs = status. kern.tbmcupm = MCUPM mailbox (0x0c0bf600, read-only; buntOS 0194).
 */
#include <sys/sysctl.h>
#include "tb375fc_cpuacct.h"
static uint32_t d_on, d_at = 15, d_until = 285, d_step_s = 5, d_tgt[3] = { 2200, 3000, 3100 }, d_stress, d_measure, d_hyst = 8, d_cool_s = 15, d_gov_s = 4, d_drop_mhz = 200;
static vm_offset_t d_base, d_tsram;
static uint32_t d_lk_ps[3], d_lk_en[3], d_lut[3][32], d_nlut[3], d_cur[3];
static volatile int d_active, d_stop;
static volatile uint64_t d_best[8]; static volatile uint32_t d_n[8], d_running;
static uint32_t d_gov, d_gov_ms = 10, d_gov_down = 5, d_floor[3], d_hispeed = 600;
static uint32_t d_boost_ms = 1200;
static uint64_t d_boost_until;
static uint32_t d_boost_hits;
static void (*d_gpu_boost_hook)(uint32_t ms);
static volatile int d_gov_run;
static uint32_t d_hw[3], d_load[3], d_util[3], d_gov_trans;
static vm_offset_t d_mcupm;
extern int psci_deep_idle_set(uint32_t mask, uint32_t param, uint32_t min_us);
extern int psci_deep_idle_stats(char *buf, size_t len);
static uint32_t di_bsd_mask, di_bsd_param, di_bsd_min_us;

static vm_offset_t d_dom(int d) { return d_base + 0x120 * d; }

static void
d_restore(const char *why)
{
    if (!d_active) return;
    psci_deep_idle_set(0, 0, 0);   /* every core back to plain WFI before LK's clocks and the return */
    d_active = 0; d_stop = 1;
    for (int d = 0; d < 3; d++) {
        *(volatile uint32_t *)(d_dom(d) + 0x88) = d_lk_ps[d];
        if (p_r32(d_dom(d), 0x84) != d_lk_en[d]) *(volatile uint32_t *)(d_dom(d) + 0x84) = d_lk_en[d];
        d_cur[d] = d_lk_ps[d]; d_hw[d] = d_lk_ps[d];
    }
    __asm__ volatile("dsb sy" ::: "memory");
    delay(2000);
    printf("tb375fc-dvfs: %s: LK steps back: perf_state %u/%u/%u enable 0x%x/0x%x/0x%x now %u/%u/%u kHz\n", why,
        p_r32(d_dom(0), 0x88), p_r32(d_dom(1), 0x88), p_r32(d_dom(2), 0x88), p_r32(d_dom(0), 0x84), p_r32(d_dom(1), 0x84),
        p_r32(d_dom(2), 0x84), p_r32(d_tsram, 0), p_r32(d_tsram, 4), p_r32(d_tsram, 8));
}

/* one sampler per CPU slot; the scheduler spreads 8 of them over the 8 CPUs */
static void
d_sampler(void *arg, __unused wait_result_t w)
{
    uint32_t loops = (uint32_t)((uintptr_t)arg >> 1);
    thread_bind_cluster_type(current_thread(), ((uintptr_t)arg & 1) ? 'P' : 'E', false);
    IOSleep(1);   /* the binding takes effect at the next context switch */
    for (uint32_t s = 0; s < loops; s++) {
        boolean_t ie = ml_set_interrupts_enabled(FALSE);
        int c = cpu_number();
        uint64_t t0, t1, ns, it = 100000, x = 0;
        t0 = mach_absolute_time();
        __asm__ volatile("1: add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n"
                         " add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n subs %1,%1,#1\n b.ne 1b"
                         : "+r"(x), "+r"(it) :: "cc");
        t1 = mach_absolute_time();
        int c2 = cpu_number();
        ml_set_interrupts_enabled(ie);
        absolutetime_to_nanoseconds(t1 - t0, &ns);
        if (c == c2 && c >= 0 && c < 8 && ns) { uint64_t mhz = 800000ULL * 1000 / ns; if (mhz > d_best[c]) d_best[c] = mhz; d_n[c]++; }
        if (loops < 1000) IOSleep(1 + (s % 3));
        if (d_stop || (loops >= 1000 && t_level)) break;
    }
    __atomic_fetch_sub(&d_running, 1, __ATOMIC_SEQ_CST);
}

static void
d_run(uint32_t loops, int prio, uint32_t wait_s)
{
    for (int c = 0; c < 8; c++) { d_best[c] = 0; d_n[c] = 0; }
    d_running = 8;
    for (int i = 0; i < 8; i++) {
        thread_t th;
        /* 4 samplers bound to the E cluster, 4 to the P cluster (sched_amp keeps kernel threads on E otherwise) */
        if (kernel_thread_start_priority(d_sampler, (void *)(((uintptr_t)loops << 1) | (i >= 4)), prio, &th) == KERN_SUCCESS) thread_deallocate(th);
        else __atomic_fetch_sub(&d_running, 1, __ATOMIC_SEQ_CST);
    }
    uint64_t t0 = b_uptime_ms();
    while (d_running && b_uptime_ms() - t0 < wait_s * 1000) IOSleep(50);
}

static void
d_report(const char *tag)
{
    printf("tb375fc-dvfs: %s est_mhz cpu0-7: %llu %llu %llu %llu | %llu %llu %llu | %llu  (samples %u %u %u %u %u %u %u %u) hot=%d mC batt=%d mA\n", tag,
        d_best[0], d_best[1], d_best[2], d_best[3], d_best[4], d_best[5], d_best[6], d_best[7],
        d_n[0], d_n[1], d_n[2], d_n[3], d_n[4], d_n[5], d_n[6], d_n[7], t_hot_mc, b_last_ma);
    t_dump(tag);
}

static int
d_idx_le(int d, uint32_t mhz)   /* the fastest index whose clock is at most mhz (the slowest index if none) */
{
    for (int i = 0; i < (int)d_nlut[d]; i++) if (d_lut[d][i] <= mhz) return i;
    return (int)d_nlut[d] - 1;
}

/* write the slower of the cap (d_cur: ramp / thermal) and the load governor's pick */
static void
d_apply(int d)
{
    uint32_t idx = d_cur[d];
    if (d_gov && d_gov_run && d_load[d] > idx) idx = d_load[d];
    if (idx >= d_nlut[d]) idx = d_nlut[d] - 1;
    if (idx == d_hw[d]) return;
    *(volatile uint32_t *)(d_dom(d) + 0x88) = idx;
    __asm__ volatile("dsb sy" ::: "memory");
    d_hw[d] = idx; d_gov_trans++;
}

static void
d_set(int d, uint32_t idx)
{
    d_cur[d] = idx;
    d_apply(d);
}

void
tb375fc_dvfs_input_boost(void)
{
    if (!d_active || !d_boost_ms || !tb_display_awake) return;
    uint64_t until = b_uptime_ms() + d_boost_ms;
    uint64_t prev = __atomic_load_n(&d_boost_until, __ATOMIC_RELAXED);
    if (until > prev) __atomic_store_n(&d_boost_until, until, __ATOMIC_RELAXED);
    __atomic_fetch_add(&d_boost_hits, 1, __ATOMIC_RELAXED);
    if (d_gov && d_gov_run) {
        /* Boost all 3 clusters (including E-cluster d=0 where kernel display/Mali/touch threads run under AMP). */
        for (int d = 0; d < 3; d++) {
            d_load[d] = 0;
            d_apply(d);
        }
    }
    if (d_gpu_boost_hook) d_gpu_boost_hook(d_boost_ms);
}

static int
d_idx_ge(int d, uint32_t mhz)   /* the slowest index whose clock is at least mhz (index 0 if none) */
{
    for (int i = (int)d_nlut[d] - 1; i >= 0; i--) if (d_lut[d][i] >= mhz) return i;
    return 0;
}

static const int d_first_cpu[3] = { 0, 4, 7 }, d_ncpu[3] = { 4, 3, 1 };

static void
d_gov_thread(__unused void *a, __unused wait_result_t w)
{
    uint64_t idle0[8] = { 0 }, idle1[8], t0 = mach_absolute_time(), t1, rep_t = t0, mhz_acc[3] = { 0 }, acc_t = 0;
    uint32_t below[3] = { 0 }, rep_trans = d_gov_trans;
    uint64_t rep_ns;
    tbcpu_idle_mach(idle0, 8);
    nanoseconds_to_absolutetime(15ULL * 1000000000ULL, &rep_ns);
    while (d_active && !d_stop && !tb_stopping) {
        IOSleep(tb_display_awake ? d_gov_ms : 200);
        t1 = mach_absolute_time();
        if (tbcpu_idle_mach(idle1, 8) < 8) continue;
        uint64_t dt = t1 - t0;
        if (!dt) continue;
        for (int d = 0; d < 3; d++) {
            uint32_t util = 0;
            for (int c = d_first_cpu[d]; c < d_first_cpu[d] + d_ncpu[d]; c++) {
                uint64_t di = idle1[c] - idle0[c];
                uint32_t u = di >= dt ? 0 : (uint32_t)(1000 - di * 1000 / dt);
                if (u > util) util = u;
            }
            d_util[d] = util;
            mhz_acc[d] += (uint64_t)d_lut[d][d_hw[d]] * dt;
            if (!d_gov) { d_load[d] = 0; below[d] = 0; continue; }
            if (d_boost_ms && b_uptime_ms() < __atomic_load_n(&d_boost_until, __ATOMIC_RELAXED)) {
                d_load[d] = 0; below[d] = 0; d_apply(d); continue;
            }
            uint32_t want = (uint32_t)((uint64_t)d_lut[d][d_hw[d]] * util * 5 / 4000);
            if (want < d_floor[d]) want = d_floor[d];
            int idx = (d_hispeed && util >= d_hispeed) ? 0 : d_idx_ge(d, want);   /* busy: straight to the cap */
            if ((uint32_t)idx < d_load[d]) { d_load[d] = idx; below[d] = 0; }
            else if ((uint32_t)idx > d_load[d]) { if (++below[d] >= d_gov_down) { d_load[d] = idx; below[d] = 0; } }
            else below[d] = 0;
            d_apply(d);
        }
        acc_t += dt;
        for (int c = 0; c < 8; c++) idle0[c] = idle1[c];
        t0 = t1;
        if (t1 - rep_t >= rep_ns && acc_t) {
            printf("tb375fc-dvfs: gov=%u avg %llu/%llu/%llu MHz util %u/%u/%u permille cap %u/%u/%u trans %u hot=%d mC batt=%d mA\n", d_gov,
                mhz_acc[0] / acc_t, mhz_acc[1] / acc_t, mhz_acc[2] / acc_t, d_util[0], d_util[1], d_util[2],
                d_lut[0][d_cur[0]], d_lut[1][d_cur[1]], d_lut[2][d_cur[2]], d_gov_trans - rep_trans, t_hot_mc, b_last_ma);
            rep_t = t1; acc_t = 0; rep_trans = d_gov_trans;
            for (int d = 0; d < 3; d++) mhz_acc[d] = 0;
        }
    }
    d_gov_run = 0;
}

static void
d_gov_begin(void)
{
    thread_t th;
    if (di_bsd_mask && !tb_stopping) { psci_deep_idle_set(di_bsd_mask, di_bsd_param, di_bsd_min_us); }
    if (d_gov_run) return;
    for (int d = 0; d < 3; d++) { d_hw[d] = p_r32(d_dom(d), 0x88); d_load[d] = 0; }
    d_gov_run = 1;
    if (kernel_thread_start_priority(d_gov_thread, NULL, 90, &th) == KERN_SUCCESS) thread_deallocate(th);
    else d_gov_run = 0;
    printf("tb375fc-dvfs: load governor thread %s (gov=%u, %u ms, down after %u)\n", d_gov_run ? "started" : "refused", d_gov, d_gov_ms, d_gov_down);
}

static char d_mcupm_buf[1536];
static void
d_mcupm_fill(void)
{
    size_t o = 0;
    d_mcupm_buf[0] = 0;
    if (!d_mcupm) { snprintf(d_mcupm_buf, sizeof(d_mcupm_buf), "unmapped"); return; }
    o += snprintf(d_mcupm_buf + o, sizeof(d_mcupm_buf) - o, "ap_ready=0x%x", p_r32(d_mcupm, 3 * 0xa0));
    for (uint32_t off = 0; off < 0xa00 && o < sizeof(d_mcupm_buf) - 24; off += 4) {
        uint32_t v = p_r32(d_mcupm, off);
        if (v) o += snprintf(d_mcupm_buf + o, sizeof(d_mcupm_buf) - o, " m%u.%u=%x", off / 0xa0, (off % 0xa0) / 4, v);
    }
}
static int
d_mcupm_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    d_mcupm_fill();
    return SYSCTL_OUT(req, d_mcupm_buf, strlen(d_mcupm_buf) + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, tbmcupm, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, d_mcupm_sysctl, "A", "MCUPM mailbox nonzero words");

static char d_stat_buf[256];
static int
d_stat_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!d_base || !d_nlut[0] || !d_nlut[1] || !d_nlut[2]) snprintf(d_stat_buf, sizeof(d_stat_buf), "inactive");
    else snprintf(d_stat_buf, sizeof(d_stat_buf), "active=%d gov=%u run=%d cap %u/%u/%u hw %u/%u/%u MHz now %u/%u/%u kHz util %u/%u/%u trans %u boost %u(%ums)",
        d_active, d_gov, d_gov_run, d_lut[0][d_cur[0]], d_lut[1][d_cur[1]], d_lut[2][d_cur[2]], d_lut[0][d_hw[0]], d_lut[1][d_hw[1]], d_lut[2][d_hw[2]],
        p_r32(d_tsram, 0), p_r32(d_tsram, 4), p_r32(d_tsram, 8), d_util[0], d_util[1], d_util[2], d_gov_trans, d_boost_hits, d_boost_ms);
    return SYSCTL_OUT(req, d_stat_buf, strlen(d_stat_buf) + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, tbdvfs, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, d_stat_sysctl, "A", "CPU DVFS status");

static int
d_gov_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int value = (int)d_gov;
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (value < 0 || value > 1) return EINVAL;
    d_gov = (uint32_t)value;
    if (!d_gov) for (int d = 0; d < 3 && d_active; d++) { d_load[d] = 0; d_apply(d); }
    printf("tb375fc-dvfs: gov -> %u\n", d_gov);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbdvfs_gov, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, d_gov_sysctl, "I", "CPU load governor 0/1");

static int
d_lim_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1)
    int k = arg2, d = k % 3;
    int value = k < 3 ? (int)d_tgt[d] : (int)d_floor[d];
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (value < 0 || value > 4000) return EINVAL;
    if (k < 3) {
        d_tgt[d] = (uint32_t)value;
        if (d_active && d_nlut[d]) {   /* a new cap at once (thermal may lower it again) */
            int idx = d_idx_le(d, value ? (uint32_t)value : d_lut[d][0]);
            d_set(d, (uint32_t)idx);
        }
    } else {
        d_floor[d] = (uint32_t)value;
    }
    printf("tb375fc-dvfs: %s%d -> %d MHz\n", k < 3 ? "cap" : "floor", d, value);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbdvfs_cap_l, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, d_lim_sysctl, "I", "");
SYSCTL_PROC(_kern, OID_AUTO, tbdvfs_cap_b, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1, d_lim_sysctl, "I", "");
SYSCTL_PROC(_kern, OID_AUTO, tbdvfs_cap_u, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 2, d_lim_sysctl, "I", "");
SYSCTL_PROC(_kern, OID_AUTO, tbdvfs_floor_l, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 3, d_lim_sysctl, "I", "");
SYSCTL_PROC(_kern, OID_AUTO, tbdvfs_floor_b, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 4, d_lim_sysctl, "I", "");
SYSCTL_PROC(_kern, OID_AUTO, tbdvfs_floor_u, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 5, d_lim_sysctl, "I", "");
/* deep idle (osfmk/arm64/psci_smp.c): kern.tbidle = cpu mask (0 off), tbidle_param, tbidle_min_us, tbidle_stat */
static char di_bsd_buf[1024];
static int
di_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1)
    uint32_t *v = arg2 == 0 ? &di_bsd_mask : (arg2 == 1 ? &di_bsd_param : &di_bsd_min_us);
    int value = (int)*v;
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (tb_stopping) return ENXIO;
    *v = (uint32_t)value;
    if (arg2 == 0 && (value & ~0xff)) return EINVAL;
    return psci_deep_idle_set(di_bsd_mask, di_bsd_param, di_bsd_min_us);
}
SYSCTL_PROC(_kern, OID_AUTO, tbidle, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, di_sysctl, "I", "deep idle cpu mask");
SYSCTL_PROC(_kern, OID_AUTO, tbidle_param, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1, di_sysctl, "I", "PSCI power_state");
SYSCTL_PROC(_kern, OID_AUTO, tbidle_min_us, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 2, di_sysctl, "I", "min residency us");
static int
di_stat_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    psci_deep_idle_stats(di_bsd_buf, sizeof(di_bsd_buf));
    return SYSCTL_OUT(req, di_bsd_buf, strlen(di_bsd_buf) + 1);
}
extern int psci_deep_idle_kick(int cpu);
static int
di_kick_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int value = 0;
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    return psci_deep_idle_kick(value);
}
SYSCTL_PROC(_kern, OID_AUTO, tbidle_kick, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, di_kick_sysctl, "I", "IPI to a core");
SYSCTL_PROC(_kern, OID_AUTO, tbidle_stat, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, di_stat_sysctl, "A", "deep idle counters");

SYSCTL_UINT(_kern, OID_AUTO, tbdvfs_hispeed, CTLFLAG_RW | CTLFLAG_LOCKED, &d_hispeed, 0, "busy permille that jumps to the cap");
SYSCTL_UINT(_kern, OID_AUTO, tbdvfs_boost_ms, CTLFLAG_RW | CTLFLAG_LOCKED, &d_boost_ms, 0, "touch input boost hold ms (0=off)");

static volatile int d_worker;
static void
d_thread_run(__unused void *a, __unused wait_result_t w)
{
    while (!tb_stopping && b_uptime_ms() / 1000 < d_at) IOSleep(500);
    if (tb_stopping) return;
    for (int d = 0; d < 3; d++) {
        d_lk_ps[d] = p_r32(d_dom(d), 0x88); d_lk_en[d] = p_r32(d_dom(d), 0x84); d_cur[d] = d_lk_ps[d]; d_hw[d] = d_lk_ps[d];
        d_nlut[d] = 0;
        for (int i = 0; i < 32; i++) { uint32_t v = p_r32(d_dom(d), 4 * i) & 0xfff; if (!v) break; d_lut[d][i] = v; d_nlut[d]++; }
        printf("tb375fc-dvfs: domain%d LK perf_state=%u (%u MHz) enable=0x%x hw_state=0x%x now=%u kHz lut %u..%u MHz (%u steps) target %u MHz\n", d,
            d_lk_ps[d], d_lk_ps[d] < d_nlut[d] ? d_lut[d][d_lk_ps[d]] : 0, d_lk_en[d], p_r32(d_dom(d), 0x8c), p_r32(d_tsram, 4 * d),
            d_nlut[d] ? d_lut[d][d_nlut[d] - 1] : 0, d_lut[d][0], d_nlut[d], d_tgt[d]);
        if (d_nlut[d] < 8 || d_lk_ps[d] >= d_nlut[d]) { printf("tb375fc-dvfs: domain%d LUT/state not as expected; nothing done\n", d); return; }
    }
    printf("tb375fc-dvfs: freq_scaling=0x%x\n", p_r32(d_base - 0x10, 0x4cc));
    d_mcupm_fill();
    printf("tb375fc-mcupm: %s\n", d_mcupm_buf);
    if (d_measure) { d_run(40, 80, 20); d_report("LK steps"); }
    d_active = 1;
    int done = 0, throttled = 0, step = 0, held = 0, recov = 0;
    struct t_gov gov = { 0 };
    uint64_t last_gov = 0;
    while (!d_stop && !tb_stopping && (!d_until || b_uptime_ms() / 1000 < d_until)) {
        /* step-wise (t_gov_step): every tbdvfs_gov_s one ~d_drop_mhz step down per domain while hot and not falling,
         * two at warn; one step back up after tbdvfs_cool_s below trip - hyst; between: hold */
        uint64_t now = b_uptime_ms();
        int dec = 0;
        if (now - last_gov >= d_gov_s * 1000) { last_gov = now; dec = t_gov_step(&gov, d_cool_s * 1000); }
        if (dec < 0) {
            for (int k = 0; k < -dec; k++)
                for (int d = 0; d < 3; d++) {
                    uint32_t cur_mhz = d_lut[d][d_cur[d]], want = cur_mhz > d_drop_mhz ? cur_mhz - d_drop_mhz : cur_mhz;
                    int idx = d_idx_le(d, want); if ((uint32_t)idx > d_lk_ps[d]) idx = d_lk_ps[d];
                    if ((uint32_t)idx > d_cur[d]) d_set(d, idx);
                }
            throttled++; held = 1;
            printf("tb375fc-dvfs: gov down x%d (live=%d mC): now %u/%u/%u MHz\n", -dec, t_live_mc, d_lut[0][d_cur[0]], d_lut[1][d_cur[1]], d_lut[2][d_cur[2]]);
            IOSleep(1000);
            continue;
        }
        if (held) {
            if (dec > 0) {   /* one step back up, then hold again until the governor says so */
                recov++;
                for (int d = 0; d < 3; d++) {
                    uint32_t cur_mhz = d_lut[d][d_cur[d]], tgt = d_tgt[d] > d_lut[d][0] ? d_lut[d][0] : d_tgt[d];
                    if (cur_mhz >= tgt) continue;
                    uint32_t want = cur_mhz + d_drop_mhz > tgt ? tgt : cur_mhz + d_drop_mhz;
                    int idx = d_idx_le(d, want);
                    if ((uint32_t)idx < d_cur[d]) d_set(d, idx);
                }
                int at_tgt = 1;
                for (int d = 0; d < 3; d++) { uint32_t tgt = d_tgt[d] > d_lut[d][0] ? d_lut[d][0] : d_tgt[d]; if (d_lut[d][d_cur[d]] < tgt && d_cur[d] > 0) at_tgt = 0; }
                printf("tb375fc-dvfs: gov up (live=%d mC): now %u/%u/%u MHz%s\n", t_live_mc, d_lut[0][d_cur[0]], d_lut[1][d_cur[1]], d_lut[2][d_cur[2]], at_tgt ? " (target)" : "");
                if (at_tgt) { held = 0; done = 1; d_gov_begin(); }
            }
            IOSleep(1000);
            continue;
        }
        if (!done) {
            int moved = 0;
            for (int d = 0; d < 3; d++) {
                uint32_t cur_mhz = d_lut[d][d_cur[d]];
                uint32_t tgt = d_tgt[d] > d_lut[d][0] ? d_lut[d][0] : d_tgt[d];
                if (cur_mhz >= tgt) continue;
                uint32_t want = cur_mhz + 300 > tgt ? tgt : cur_mhz + 300;
                int idx = d_idx_le(d, want);               /* never past the target */
                if ((uint32_t)idx < d_cur[d]) { d_set(d, idx); moved = 1; }
            }
            if (!moved) { done = 1; d_gov_begin(); }
            else {
                step++;
                delay(2000);
                uint32_t k0 = p_r32(d_tsram, 0), k1 = p_r32(d_tsram, 4), k2 = p_r32(d_tsram, 8);
                /* domain 1/2 not following with ENABLE 0: enable them as Linux does (restored to 0 at the end) */
                for (int d = 1; d < 3; d++) {
                    uint32_t k = p_r32(d_tsram, 4 * d);
                    if (k / 1000 != d_lut[d][d_cur[d]] && !p_r32(d_dom(d), 0x84)) {
                        *(volatile uint32_t *)(d_dom(d) + 0x84) = 1; __asm__ volatile("dsb sy" ::: "memory");
                        delay(2000);
                        printf("tb375fc-dvfs: domain%d did not follow (%u kHz); ENABLE=1 -> %u kHz hw_state=0x%x\n", d, k, p_r32(d_tsram, 4 * d), p_r32(d_dom(d), 0x8c));
                    }
                }
                printf("tb375fc-dvfs: step %d at %llus: set %u/%u/%u MHz (idx %u/%u/%u) -> now %u/%u/%u kHz\n", step, b_uptime_ms() / 1000,
                    d_lut[0][d_cur[0]], d_lut[1][d_cur[1]], d_lut[2][d_cur[2]], d_cur[0], d_cur[1], d_cur[2], k0, k1, k2);
                IOSleep(300);
                if (d_measure) {
                    d_run(40, 80, 20);
                    char tag[48]; snprintf(tag, sizeof(tag), "step %d", step); d_report(tag);
                }
                if (t_emerg) break;
                for (uint32_t w = 0; w < d_step_s && t_live_mc < (int)t_trip * 1000; w++) IOSleep(1000);
                continue;
            }
            if (d_stress) {
                uint32_t secs = d_stress > 60 ? 60 : d_stress;
                printf("tb375fc-dvfs: all-CPU load %us at %u/%u/%u MHz from hot=%d mC batt=%d mA\n", secs,
                    d_lut[0][d_cur[0]], d_lut[1][d_cur[1]], d_lut[2][d_cur[2]], t_hot_mc, b_last_ma);
                /* ~0.6 ms per loop at 1300 MHz; enough loops for secs, stopped early by d_stop */
                d_run(secs * 3000, 20, secs + 5);
                d_report("under load");
                d_stress = 0;
            }
        }
        IOSleep(1000);
    }
    printf("tb375fc-dvfs: summary: %d steps, %d throttles, %d recoveries, final %u/%u/%u MHz\n", step, throttled, recov, d_lut[0][d_cur[0]], d_lut[1][d_cur[1]], d_lut[2][d_cur[2]]);
    d_restore("timed restore");
    IOSleep(300);
    if (d_measure) { d_run(40, 80, 20); d_report("after restore"); }
}

static void
d_thread(void *p, wait_result_t w)
{
    d_thread_run(p, w);
    d_worker = 0;
}
static void
tbdvfs_start(void)
{
    thread_t th;
    PE_parse_boot_argn("tbdvfs", &d_on, sizeof(d_on));
    PE_parse_boot_argn("tbdvfs_at", &d_at, sizeof(d_at));
    if (tb_resident) d_until = 0;
    PE_parse_boot_argn("tbdvfs_until", &d_until, sizeof(d_until));
    PE_parse_boot_argn("tbdvfs_step_s", &d_step_s, sizeof(d_step_s));
    PE_parse_boot_argn("tbdvfs_hyst", &d_hyst, sizeof(d_hyst));
    PE_parse_boot_argn("tbdvfs_cool_s", &d_cool_s, sizeof(d_cool_s));
    PE_parse_boot_argn("tbdvfs_gov_s", &d_gov_s, sizeof(d_gov_s));
    PE_parse_boot_argn("tbdvfs_drop", &d_drop_mhz, sizeof(d_drop_mhz));
    if (d_gov_s < 1) d_gov_s = 1;
    if (d_drop_mhz < 100) d_drop_mhz = 100;
    if (d_hyst < 3) d_hyst = 3;
    if (d_hyst > 20) d_hyst = 20;
    if (d_cool_s < 5) d_cool_s = 5;
    PE_parse_boot_argn("tbdvfs_l", &d_tgt[0], sizeof(d_tgt[0]));
    PE_parse_boot_argn("tbdvfs_b", &d_tgt[1], sizeof(d_tgt[1]));
    PE_parse_boot_argn("tbdvfs_u", &d_tgt[2], sizeof(d_tgt[2]));
    PE_parse_boot_argn("tbdvfs_stress", &d_stress, sizeof(d_stress));
    PE_parse_boot_argn("tbdvfs_measure", &d_measure, sizeof(d_measure));
    PE_parse_boot_argn("tbdvfs_gov", &d_gov, sizeof(d_gov));
    PE_parse_boot_argn("tbdvfs_gov_ms", &d_gov_ms, sizeof(d_gov_ms));
    PE_parse_boot_argn("tbdvfs_gov_down", &d_gov_down, sizeof(d_gov_down));
    PE_parse_boot_argn("tbdvfs_floor_l", &d_floor[0], sizeof(d_floor[0]));
    PE_parse_boot_argn("tbdvfs_floor_b", &d_floor[1], sizeof(d_floor[1]));
    PE_parse_boot_argn("tbdvfs_floor_u", &d_floor[2], sizeof(d_floor[2]));
    PE_parse_boot_argn("tbdvfs_hispeed", &d_hispeed, sizeof(d_hispeed));
    PE_parse_boot_argn("tbidle", &di_bsd_mask, sizeof(di_bsd_mask));
    PE_parse_boot_argn("tbidle_param", &di_bsd_param, sizeof(di_bsd_param));
    PE_parse_boot_argn("tbidle_min_us", &di_bsd_min_us, sizeof(di_bsd_min_us));
    di_bsd_mask &= 0xff;
    if (d_gov_ms < 4) d_gov_ms = 4;
    if (d_gov_down < 1) d_gov_down = 1;
    d_mcupm = p_map(0x0c0bf600, 0xa00);
    if (!d_on || !t_on) return;                       /* never without the thermal guard */
    if (d_step_s < 5) d_step_s = 5;
    d_base = p_map(0x11bc10, 0x400);
    d_tsram = p_map(0x114210, 0x10);
    if (!d_base || !d_tsram) return;
    t_hook_dvfs = d_restore;
    d_worker = 1;
    if (kernel_thread_start_priority(d_thread, NULL, 81, &th) == KERN_SUCCESS) thread_deallocate(th);
    else d_worker = 0;
}
