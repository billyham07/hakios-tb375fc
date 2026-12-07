/* SPDX-License-Identifier: MIT
 * Real per-CPU Mach tick deltas and libproc task CPU deltas for TB375FC.
 * proc_taskinfo ABI: XNU bsd/sys/proc_info.h (PROC_PIDTASKINFO = 4).
 * Usage: tb375fc-perfstat [seconds=180] [interval=5]. No busy-loop workload.
 */
#include <mach/mach.h>
#include <mach/mach_host.h>
#include <mach/mach_time.h>
#include <mach/processor_info.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern int proc_listallpids(void *, int);
extern int proc_pidinfo(int, int, uint64_t, void *, int);
extern int proc_name(int, void *, uint32_t);
struct proc_taskinfo_abi {
    uint64_t virtual_size, resident_size, total_user, total_system, threads_user, threads_system;
    int32_t policy, faults, pageins, cow_faults, messages_sent, messages_received;
    int32_t syscalls_mach, syscalls_unix, csw, threadnum, numrunning, priority;
};
#define PROCS 4096
#define CPUS 64
struct task_sample { int pid; uint64_t cpu, rss; char name[128]; };
struct snapshot {
    uint64_t ns;
    natural_t ncpu;
    uint32_t ticks[CPUS][CPU_STATE_MAX];
    unsigned ntask;
    struct task_sample tasks[PROCS];
};
static struct snapshot samples[2];
static mach_timebase_info_data_t timebase;
static uint64_t now_ns(void) { return mach_absolute_time() * timebase.numer / timebase.denom; }
static int capture(struct snapshot *s) {
    processor_info_array_t info = NULL;
    mach_msg_type_number_t count = 0;
    natural_t ncpu = 0;
    kern_return_t kr = host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO, &ncpu, &info, &count);
    if (kr != KERN_SUCCESS || ncpu > CPUS || count < ncpu * CPU_STATE_MAX) {
        fprintf(stderr, "host_processor_info: kr=%d ncpu=%u count=%u\n", kr, ncpu, count);
        if (info) vm_deallocate(mach_task_self(), (vm_address_t)info, count * sizeof(integer_t));
        return -1;
    }
    s->ns = now_ns(); s->ncpu = ncpu;
    for (unsigned c = 0; c < ncpu; ++c)
        for (unsigned k = 0; k < CPU_STATE_MAX; ++k) s->ticks[c][k] = (uint32_t)info[c * CPU_STATE_MAX + k];
    vm_deallocate(mach_task_self(), (vm_address_t)info, count * sizeof(integer_t));
    int pids[PROCS], n = proc_listallpids(pids, sizeof(pids));
    if (n < 0) { perror("proc_listallpids"); return -1; }
    if (n > PROCS) n = PROCS;
    s->ntask = 0;
    for (int i = 0; i < n; ++i) {
        struct proc_taskinfo_abi t;
        if (proc_pidinfo(pids[i], 4, 0, &t, sizeof(t)) != sizeof(t)) continue;
        struct task_sample *p = &s->tasks[s->ntask++];
        /* XNU fill_taskprocinfo returns recount_times_mach, not nanoseconds. */
        p->pid = pids[i];
        p->cpu = (t.total_user + t.total_system) * timebase.numer / timebase.denom;
        p->rss = t.resident_size;
        memset(p->name, 0, sizeof(p->name));
        proc_name(p->pid, p->name, sizeof(p->name) - 1);
    }
    return 0;
}
struct task_delta { struct task_sample *task; uint64_t ns; };
static int compare(const void *a, const void *b) {
    uint64_t x = ((const struct task_delta *)a)->ns, y = ((const struct task_delta *)b)->ns;
    return x > y ? -1 : x < y ? 1 : 0;
}
static void json_string(const char *s) {
    putchar('"');
    for (; *s; ++s) {
        if (*s == '"' || *s == '\\') putchar('\\');
        putchar((unsigned char)*s < 32 ? ' ' : *s);
    }
    putchar('"');
}
static void report(struct snapshot *a, struct snapshot *b) {
    uint64_t elapsed = b->ns - a->ns;
    double cores = 0;
    printf("{\"uptime_s\":%.3f,\"interval_s\":%.3f,\"mach_timebase\":[%u,%u],\"cpus\":[",
           b->ns / 1e9, elapsed / 1e9, timebase.numer, timebase.denom);
    for (unsigned c = 0; c < b->ncpu && c < a->ncpu; ++c) {
        uint64_t total = 0, d[CPU_STATE_MAX];
        for (unsigned k = 0; k < CPU_STATE_MAX; ++k) { d[k] = (uint32_t)(b->ticks[c][k] - a->ticks[c][k]); total += d[k]; }
        double scale = total ? 100.0 / total : 0;
        cores += total ? (double)(total - d[CPU_STATE_IDLE]) / total : 0;
        printf("%s{\"cpu\":%u,\"user\":%.2f,\"system\":%.2f,\"idle\":%.2f}", c ? "," : "", c,
               d[CPU_STATE_USER] * scale, d[CPU_STATE_SYSTEM] * scale, d[CPU_STATE_IDLE] * scale);
    }
    printf("],\"busy_cores\":%.3f,\"top\":[", cores);
    struct task_delta deltas[PROCS]; unsigned n = 0;
    for (unsigned i = 0; i < b->ntask; ++i) {
        struct task_sample *p = &b->tasks[i];
        for (unsigned j = 0; j < a->ntask; ++j) if (p->pid == a->tasks[j].pid && !strcmp(p->name, a->tasks[j].name)) {
            if (p->cpu >= a->tasks[j].cpu) deltas[n++] = (struct task_delta){p, p->cpu - a->tasks[j].cpu};
            break;
        }
    }
    qsort(deltas, n, sizeof(deltas[0]), compare);
    for (unsigned i = 0; i < n && i < 10; ++i) {
        struct task_sample *p = deltas[i].task;
        printf("%s{\"pid\":%d,\"name\":", i ? "," : "", p->pid); json_string(p->name);
        printf(",\"cpu_pct\":%.2f,\"rss_mib\":%.2f}", elapsed ? 100.0 * deltas[i].ns / elapsed : 0, p->rss / 1048576.0);
    }
    puts("]}"); fflush(stdout);
}
int main(int argc, char **argv) {
    unsigned seconds = argc > 1 ? (unsigned)atoi(argv[1]) : 180;
    unsigned interval = argc > 2 ? (unsigned)atoi(argv[2]) : 5;
    if (interval < 1 || interval > 60 || seconds < interval || seconds > 1800) return 2;
    mach_timebase_info(&timebase);
    if (capture(&samples[0])) return 1;
    uint64_t end = now_ns() + (uint64_t)seconds * 1000000000;
    unsigned prev = 0;
    while (now_ns() < end) {
        sleep(interval);
        unsigned cur = prev ^ 1;
        if (capture(&samples[cur])) return 1;
        report(&samples[prev], &samples[cur]);
        prev = cur;
    }
    return 0;
}
