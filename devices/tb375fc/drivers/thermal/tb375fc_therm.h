/*
 * TB375FC thermal guard (read-only sensors; boot-arg tbtherm=1 default on). Included by hakios.tb375fc_wdt.c.
 * Every 500 ms: therm_intf SRAM 0x114000 (MCUPM-written, milli-C): per-CPU 0x00..0x1c, cluster max 0x220..0x228;
 * battery temperature from the gauge thread. Values outside -20..150 C (e.g. 666666666 = no sensor) are ignored.
 * Only live CPU temperatures control throttling/emergency. The cluster MAX_TEMP
 * words latch history (LOS can show 95 C there while its live CPUs are 25 C).
 * LOS TTJ readback: CPU 102533, GPU 105000 mC; hardware thermal-zone trip 119000 mC.
 * - live >= tbtherm_warn (default 90 C): t_level = 1
 * - live >= tbtherm_max (default 100 C) on 2 samples, or battery >= 50 C: emergency -- the DVFS and GPU
 *   hooks put LK's values back, the charger thread restores LK's charger values, then loader_return_early()
 *   takes the same way back to LOS as the timed return (data volume saved first).
 * A summary every 30 s and immediately on a throttle transition; MAX_TEMP is telemetry only.
 * tbtherm_max is clamped to 30..110 C (below the observed 119 C hardware trip).
 */
extern void loader_return_early(const char *why);

static uint32_t t_on = 1, t_warn = 90, t_max = 100, t_from = 0;
static volatile int t_level, t_hot_mc, t_emerg, t_live_mc = -100000, t_avg_mc = -100000;   /* hottest / mean of the valid CPU sensors */
static void (*t_hook_dvfs)(const char *), (*t_hook_gpu)(const char *);

static int t_valid(int32_t v) { return v > -20000 && v < 150000; }

/*
 * Step-wise governor (after Linux thermal step_wise): one decision per call from the live CPU sensors.
 *   live >= tbtherm_warn (t_level)                -> -2 (two steps down)
 *   live >= tbtherm_trip and not falling (>-0.3 C) -> -1 (one step down); above trip but falling -> hold
 *   live <  trip - tbtherm_hyst for up_ms         -> +1 (one step up; the timer restarts)
 *   otherwise                                     ->  0 (hold)
 * Each user keeps its own struct t_gov and period. The CPU steers on the hottest core (the A715 hot spot swings
 * 25 C in 0.5 s at 3.35 GHz); the GPU on the mean of the eight sensors (bulk die heat; 20261112T155356Z showed
 * GPU steps do not cool the CPU hot spot and do not change UI fps). 100 C emergency unchanged.
 */
static uint32_t t_trip = 85, t_hyst = 5;
struct t_gov { int avg, prev; uint64_t cool_since; uint32_t downs, ups; };   /* avg: steer on the sensor mean, not the hottest core */
static int
t_gov_step(struct t_gov *g, uint32_t up_ms)
{
    int T = g->avg ? t_avg_mc : t_live_mc, r = 0; uint64_t now = b_uptime_ms();
    if (T <= -20000) return 0;
    if (g->avg ? T >= (int)t_warn * 1000 : t_level) r = -2;
    else if (T >= (int)t_trip * 1000) r = (T >= g->prev - 300) ? -1 : 0;
    if (r < 0 || T >= ((int)t_trip - (int)t_hyst) * 1000) g->cool_since = 0;
    else {
        if (!g->cool_since) g->cool_since = now;
        if (now - g->cool_since >= up_ms) { r = 1; g->cool_since = now; }
    }
    g->prev = T;
    if (r < 0) g->downs++; else if (r > 0) g->ups++;
    return r;
}

static void
t_emergency(const char *why, int mc)
{
    if (t_emerg) return;
    t_emerg = 1;
    printf("tb375fc-therm: EMERGENCY (%s) %d.%03d C at %llus: restoring and returning to LOS early\n",
        why, mc / 1000, (mc < 0 ? -mc : mc) % 1000, b_uptime_ms() / 1000);
    if (t_hook_dvfs) t_hook_dvfs("thermal emergency");
    if (t_hook_gpu) t_hook_gpu("thermal emergency");
    c_emerg = 1;
    for (int i = 0; i < 12 && !c_emerg_done; i++) IOSleep(250);
    printf("tb375fc-therm: charger restore %s; loader_return_early\n", c_emerg_done ? "done" : "not confirmed (charger thread stopped)");
    loader_return_early("tb375fc thermal guard");
}

static vm_offset_t t_sram;
static void
t_dump(const char *tag)
{
    if (!t_sram) return;
    printf("tb375fc-therm: %s cpu0-7 %d %d %d %d | %d %d %d | %d  cluster-history %d %d %d (m C)\n", tag,
        (int32_t)p_r32(t_sram, 0x00), (int32_t)p_r32(t_sram, 0x04), (int32_t)p_r32(t_sram, 0x08), (int32_t)p_r32(t_sram, 0x0c),
        (int32_t)p_r32(t_sram, 0x10), (int32_t)p_r32(t_sram, 0x14), (int32_t)p_r32(t_sram, 0x18), (int32_t)p_r32(t_sram, 0x1c),
        (int32_t)p_r32(t_sram, 0x220), (int32_t)p_r32(t_sram, 0x224), (int32_t)p_r32(t_sram, 0x228));
}

static void
t_thread(__unused void *a, __unused wait_result_t w)
{
    vm_offset_t t = p_map(0x114000, 0x400);
    int over = 0, previous_level = -1; uint64_t next_log = 0; int peak = -100000;
    if (!t) { printf("tb375fc-therm: map failed\n"); return; }
    t_sram = t;
    {   /* the CPU topology XNU built from the ADT (AMP: E cluster 0, P cluster 1) */
        const ml_topology_info_t *ti = ml_get_topology_info();
        printf("tb375fc-topo: %u cpus %u clusters types=0x%x (E %u cpus, P %u cpus)\n", ti->num_cpus, ti->num_clusters,
            ti->cluster_types, ti->cluster_type_num_cpus[CLUSTER_TYPE_E], ti->cluster_type_num_cpus[CLUSTER_TYPE_P]);
        for (unsigned c = 0; c < ti->num_clusters; c++)
            printf("tb375fc-topo: cluster %u type %d first cpu %u mask 0x%llx\n", ti->clusters[c].cluster_id,
                (int)ti->clusters[c].cluster_type, ti->clusters[c].first_cpu_id, (unsigned long long)ti->clusters[c].cpu_mask);
    }
    for (;;) {
        int hot = -100000, which = -1, n = 0, sum = 0;
        for (int i = 0; i < 8; i++) { int32_t v = (int32_t)p_r32(t, 4 * i); if (t_valid(v)) { n++; sum += v; if (v > hot) { hot = v; which = i; } } }
        int batt = b_last_temp_c100 * 10;   /* milli-C */
        if (n > 0) {
            t_avg_mc = sum / n;
            t_hot_mc = t_live_mc = hot;
            if (hot > peak) peak = hot;
        } else if (t_live_mc > -20000) {
            hot = t_live_mc;
        }
        int history = -100000;
        for (int i = 0; i < 3; i++) { int32_t v = (int32_t)p_r32(t, 0x220 + 4 * i); if (t_valid(v) && v > history) history = v; }
        uint64_t now = b_uptime_ms();
        t_level = hot >= (int)t_warn * 1000 ? 1 : 0;
        if (now / 1000 >= t_from) {
            over = hot >= (int)t_max * 1000 ? over + 1 : 0;
            if (over >= 2) t_emergency("live cpu sensor", hot);
            if (b_last_temp_c100 >= 5000) t_emergency("battery", batt);
        }
        if (now >= next_log || t_level != previous_level) {
            previous_level = t_level;
            next_log = now + 30000;
            t_dump("sensors");
            printf("tb375fc-therm: %llus hottest=%d.%03d C (sensor %d, %d valid) peak=%d.%03d C history=%d mC battery=%d.%02d C level=%d warn=%u max=%u\n",
                now / 1000, hot / 1000, (hot < 0 ? -hot : hot) % 1000, which, n, peak / 1000, (peak < 0 ? -peak : peak) % 1000, history,
                b_last_temp_c100 / 100, (b_last_temp_c100 < 0 ? -b_last_temp_c100 : b_last_temp_c100) % 100, t_level, t_warn, t_max);
        }
        if (t_emerg) return;
        IOSleep(500);
    }
}

static void
tbtherm_start(void)
{
    thread_t th;
    PE_parse_boot_argn("tbtherm", &t_on, sizeof(t_on));
    PE_parse_boot_argn("tbtherm_warn", &t_warn, sizeof(t_warn));
    PE_parse_boot_argn("tbtherm_max", &t_max, sizeof(t_max));
    PE_parse_boot_argn("tbtherm_from", &t_from, sizeof(t_from));
    PE_parse_boot_argn("tbtherm_trip", &t_trip, sizeof(t_trip));
    PE_parse_boot_argn("tbtherm_hyst", &t_hyst, sizeof(t_hyst));
    if (t_hyst < 2) t_hyst = 2;
    if (t_hyst > 20) t_hyst = 20;
    if (!t_on) return;
    if (t_max < 30) t_max = 30;
    if (t_max > 110) t_max = 110;
    if (t_warn > t_max) t_warn = t_max;
    if (t_trip > t_warn) t_trip = t_warn;
    printf("tb375fc-therm: guard on: step-wise trip %u C (hyst %u C), warn %u C, emergency %u C (from %us)\n", t_trip, t_hyst, t_warn, t_max, t_from);
    if (kernel_thread_start_priority(t_thread, NULL, MAXPRI_KERNEL - 1, &th) == KERN_SUCCESS) thread_deallocate(th);
}
