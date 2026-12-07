/*
 * TB375FC: per-thread CPU accounting dumped to the USB live log.
 * See tb375fc_cpuacct.h. Compiled as osfmk/kern/tb375fc_cpuacct.c so it can
 * walk the task list, read Recount P/E times, and sample cpu_active_thread.
 */
#include <mach/mach_types.h>
#include <mach/thread_info.h>
#include <kern/thread.h>
#include <kern/task.h>
#include <kern/processor.h>
#include <kern/queue.h>
#include <kern/locks.h>
#include <kern/sched.h>
#include <kern/recount.h>
#include <kern/clock.h>
#include <arm/cpu_data_internal.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <kern/misc_protos.h>
#include <kern/backtrace.h>
#include <string.h>
#include "tb375fc_cpuacct.h"

extern void IOSleep(unsigned int milliseconds);
extern void *get_bsdtask_info(task_t t);
extern int proc_pid(struct proc *p);
extern char *proc_best_name(struct proc *p);
typedef int (*cmpfunc_t)(const void *a, const void *b);
extern void qsort(void *a, size_t n, size_t es, cmpfunc_t cmp);
extern void thread_reference(thread_t thread);
extern void thread_deallocate(thread_t thread);

volatile int acct_worker;
volatile uint32_t tbcpuacct_ms = 5;
extern volatile int tb_display_awake __attribute__((weak));
extern volatile int tb_lpm_quiet __attribute__((weak));
static volatile int acct_stop;
static uint32_t acct_on = 1, acct_period = 15, acct_at = 30, acct_top = 16, acct_ustack = 1;

#define UMAX 96
#define UDEPTH 6

struct ustack {
	uint64_t tid;
	uint32_t n;
	int err;
	uintptr_t pc[UDEPTH];
};

static struct ustack ustacks[UMAX];
static int nustack;
static thread_t uref[UMAX];
static int nuref;

#define AMAX 768
#define SMAX 512
#define SHASH 1024
#define NCPU 8

struct snap {
	uint64_t tid;
	uint64_t total;
	uint64_t ptime;
	uint64_t etime;
	int pid;
	int last_cpu;
	int idle;
	char proc[20];
	char name[40];
};

struct samp {
	uint64_t tid;
	uint32_t n[NCPU];
};

static struct snap cur[AMAX], prev[AMAX];
static int ncur, nprev, have_prev;
static struct samp smp[SMAX];
static int nsmp;
static uint16_t smap[SHASH];
static uint32_t samp_dropped, samp_total[NCPU];

static void
copy_clean(char *dst, size_t n, const char *src)
{
	size_t i = 0;

	if (src == NULL) {
		dst[0] = '\0';
		return;
	}
	for (; i + 1 < n && src[i] != '\0'; i++) {
		char c = src[i];
		dst[i] = (c >= 32 && c < 127 && c != '"') ? c : '?';
	}
	dst[i] = '\0';
}

static uint64_t
mach_to_ms(uint64_t ticks)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(ticks, &ns);
	return ns / 1000000ULL;
}

static void
samp_clear(void)
{
	int c;

	nsmp = 0;
	samp_dropped = 0;
	memset(smap, 0, sizeof(smap));
	for (c = 0; c < NCPU; c++) {
		samp_total[c] = 0;
	}
}

static struct samp *
samp_get(uint64_t tid, int create)
{
	uint32_t h, p;

	h = (uint32_t)(tid ^ (tid >> 32));
	h ^= h >> 16;
	for (p = 0; p < SHASH; p++) {
		uint32_t i = (h + p) & (SHASH - 1);
		uint16_t sl = smap[i];

		if (sl != 0 && smp[sl - 1].tid == tid) {
			return &smp[sl - 1];
		}
		if (sl == 0) {
			if (!create || nsmp >= SMAX) {
				return NULL;
			}
			smp[nsmp].tid = tid;
			memset(smp[nsmp].n, 0, sizeof(smp[nsmp].n));
			smap[i] = (uint16_t)(nsmp + 1);
			return &smp[nsmp++];
		}
	}
	return NULL;
}

static void
sample_cpus(void)
{
	int maxc, n, c;
	uint64_t tids[NCPU];
	boolean_t ie;

	maxc = ml_get_max_cpu_number();
	if (maxc < 0) {
		return;
	}
	if (maxc >= NCPU) {
		maxc = NCPU - 1;
	}
	n = maxc + 1;
	ie = ml_set_interrupts_enabled(FALSE);
	for (c = 0; c < n; c++) {
		cpu_data_t *cd;
		thread_t t;

		tids[c] = 0;
		cd = cpu_datap(c);
		if (cd == NULL) {
			continue;
		}
		t = cd->cpu_active_thread;
		if (t == THREAD_NULL) {
			continue;
		}
		tids[c] = thread_tid(t);
	}
	ml_set_interrupts_enabled(ie);
	for (c = 0; c < n; c++) {
		struct samp *s;

		if (tids[c] == 0) {
			continue;
		}
		s = samp_get(tids[c], 1);
		if (s == NULL) {
			samp_dropped++;
			continue;
		}
		s->n[c]++;
		samp_total[c]++;
	}
}

static void
capture_ustacks(void)
{
	int i;

	nustack = 0;
	if (!acct_ustack) {
		for (i = 0; i < nuref; i++) {
			thread_deallocate(uref[i]);
			uref[i] = THREAD_NULL;
		}
		nuref = 0;
		return;
	}
	for (i = 0; i < nuref; i++) {
		thread_t thread = uref[i];
		struct backtrace_control ctl = BTCTL_INIT;
		struct backtrace_user_info info = BTUINFO_INIT;
		struct ustack *u;

		if (thread == THREAD_NULL) {
			continue;
		}
		if (nustack < UMAX &&
		    (thread->state & (TH_TERMINATE | TH_TERMINATE2)) == 0) {
			u = &ustacks[nustack];
			memset(u, 0, sizeof(*u));
			u->tid = thread_tid(thread);
			ctl.btc_user_thread = thread;
			u->n = backtrace_user(u->pc, UDEPTH, &ctl, &info);
			u->err = info.btui_error;
			nustack++;
		}
		thread_deallocate(thread);
		uref[i] = THREAD_NULL;
	}
	nuref = 0;
}

static struct ustack *
find_ustack(uint64_t tid)
{
	int i;

	for (i = 0; i < nustack; i++) {
		if (ustacks[i].tid == tid) {
			return &ustacks[i];
		}
	}
	return NULL;
}

static void
take_snap(void)
{
	task_t task;

	ncur = 0;
	lck_mtx_lock(&tasks_threads_lock);
	queue_iterate(&tasks, task, task_t, tasks) {
		thread_t thread;
		struct proc *p;
		int pid;
		const char *pname;

		if (task == TASK_NULL) {
			continue;
		}
		task_lock(task);
		p = (struct proc *)get_bsdtask_info(task);
		pid = (p != NULL) ? proc_pid(p) : 0;
		pname = (p != NULL) ? proc_best_name(p) : NULL;
		if (pname == NULL || pname[0] == '\0') {
			pname = (task == kernel_task) ? "kernel_task" : "?";
		}
		queue_iterate(&task->threads, thread, thread_t, task_threads) {
			struct snap *s;
			struct recount_times_mach tm;
			struct recount_usage lv[RCT_CPU_KIND_COUNT];
			char tname[MAXTHREADNAMESIZE];

			if (ncur >= AMAX) {
				break;
			}
			if (thread == THREAD_NULL) {
				continue;
			}
			if (thread->state & (TH_TERMINATE | TH_TERMINATE2)) {
				continue;
			}
			s = &cur[ncur];
			memset(s, 0, sizeof(*s));
			s->tid = thread_tid(thread);
			s->pid = pid;
			s->idle = (thread->state & TH_IDLE) ? 1 : 0;
			s->last_cpu = -1;
			if (thread->last_processor != PROCESSOR_NULL) {
				s->last_cpu = thread->last_processor->cpu_id;
			}
			copy_clean(s->proc, sizeof(s->proc), pname);
			tname[0] = '\0';
			thread_get_thread_name(thread, tname);
			if (s->idle && tname[0] == '\0') {
				strlcpy(tname, "idle", sizeof(tname));
			}
			copy_clean(s->name, sizeof(s->name), tname);
			tm = recount_thread_times(thread);
			s->total = tm.rtm_user + tm.rtm_system;
			memset(lv, 0, sizeof(lv));
			recount_thread_perf_level_usage(thread, lv);
			s->ptime = lv[RCT_CPU_PERFORMANCE].ru_user_time_mach +
			    lv[RCT_CPU_PERFORMANCE].ru_system_time_mach;
			s->etime = lv[RCT_CPU_EFFICIENCY].ru_user_time_mach +
			    lv[RCT_CPU_EFFICIENCY].ru_system_time_mach;
			if (!s->idle && task != kernel_task && nuref < UMAX &&
			    (strcmp(s->proc, "backboardd") == 0 ||
			    strcmp(s->proc, "SpringBoard") == 0)) {
				thread_reference(thread);
				uref[nuref++] = thread;
			}
			ncur++;
		}
		task_unlock(task);
		if (ncur >= AMAX) {
			break;
		}
	}
	lck_mtx_unlock(&tasks_threads_lock);
	capture_ustacks();
}

static int
find_prev(uint64_t tid)
{
	int i;

	for (i = 0; i < nprev; i++) {
		if (prev[i].tid == tid) {
			return i;
		}
	}
	return -1;
}

static const struct snap *
find_cur_tid(uint64_t tid)
{
	int i;

	for (i = 0; i < ncur; i++) {
		if (cur[i].tid == tid) {
			return &cur[i];
		}
	}
	return NULL;
}

struct row {
	int idx;
	uint64_t dtotal;
	uint64_t dp;
	uint64_t de;
};

static int
cmp_row(const void *a, const void *b)
{
	const struct row *x = a;
	const struct row *y = b;

	if (x->dtotal < y->dtotal) {
		return 1;
	}
	if (x->dtotal > y->dtotal) {
		return -1;
	}
	return 0;
}

struct prow {
	int pid;
	char proc[20];
	uint64_t dtotal;
	uint64_t dp;
	uint64_t de;
};

static int
cmp_prow(const void *a, const void *b)
{
	const struct prow *x = a;
	const struct prow *y = b;

	if (x->dtotal < y->dtotal) {
		return 1;
	}
	if (x->dtotal > y->dtotal) {
		return -1;
	}
	return 0;
}

static void
print_pct(uint64_t part_ms, uint64_t win_ms, char *buf, size_t n)
{
	uint64_t tenth;

	if (win_ms == 0) {
		strlcpy(buf, "?", n);
		return;
	}
	tenth = (part_ms * 1000ULL) / win_ms;
	snprintf(buf, n, "%llu.%llu", (unsigned long long)(tenth / 10),
	    (unsigned long long)(tenth % 10));
}

static void
dump_cpu_samples(int cpu, uint64_t now_s)
{
	int i, shown, j;
	uint32_t tot = samp_total[cpu];
	struct {
		uint32_t n;
		int si;
	} top[8];

	if (tot == 0) {
		printf("tb375fc-cpuacct: t=%llus cpu%d samples=0\n",
		    (unsigned long long)now_s, cpu);
		return;
	}
	memset(top, 0, sizeof(top));
	for (i = 0; i < nsmp; i++) {
		uint32_t n = smp[i].n[cpu];
		if (n == 0) {
			continue;
		}
		for (j = 0; j < 8; j++) {
			if (n > top[j].n) {
				int k;
				for (k = 7; k > j; k--) {
					top[k] = top[k - 1];
				}
				top[j].n = n;
				top[j].si = i;
				break;
			}
		}
	}
	printf("tb375fc-cpuacct: t=%llus cpu%d samples=%u dropped=%u top:",
	    (unsigned long long)now_s, cpu, tot, samp_dropped);
	shown = 0;
	for (i = 0; i < 8; i++) {
		const struct snap *s;
		char pct[16];
		const char *proc;
		const char *name;

		if (top[i].n == 0) {
			break;
		}
		s = find_cur_tid(smp[top[i].si].tid);
		proc = (s != NULL) ? s->proc : "?";
		name = (s != NULL && s->name[0]) ? s->name : "";
		print_pct((uint64_t)top[i].n, (uint64_t)tot, pct, sizeof(pct));
		if (name[0] != '\0') {
			printf(" %s/\"%s\" %s%%", proc, name, pct);
		} else {
			printf(" %s/%llx %s%%", proc,
			    (unsigned long long)smp[top[i].si].tid, pct);
		}
		shown++;
	}
	printf("\n");
	(void)shown;
}

static struct row rows[AMAX];
static struct prow procs[256];

static void
snapshot_and_dump(uint64_t now_s, uint64_t win_ms)
{
	int nproc = 0, i, j, nout;
	uint64_t sum = 0, sump = 0, sume = 0, sum_idle = 0;
	char busy[16], pshare[16], eshare[16];

	take_snap();
	if (!have_prev) {
		printf("tb375fc-cpuacct: t=%llus baseline threads=%d samples=%u\n",
		    (unsigned long long)now_s, ncur, samp_total[0] + samp_total[1] +
		    samp_total[2] + samp_total[3] + samp_total[4] + samp_total[5] +
		    samp_total[6] + samp_total[7]);
		memcpy(prev, cur, sizeof(cur[0]) * ncur);
		nprev = ncur;
		have_prev = 1;
		for (i = 0; i < NCPU; i++) {
			dump_cpu_samples(i, now_s);
		}
		return;
	}

	nout = 0;
	for (i = 0; i < ncur; i++) {
		int pi = find_prev(cur[i].tid);
		uint64_t base_t = (pi >= 0) ? prev[pi].total : 0;
		uint64_t base_p = (pi >= 0) ? prev[pi].ptime : 0;
		uint64_t base_e = (pi >= 0) ? prev[pi].etime : 0;
		uint64_t dt, dp, de;

		if (cur[i].total < base_t) {
			continue;
		}
		dt = cur[i].total - base_t;
		dp = (cur[i].ptime >= base_p) ? cur[i].ptime - base_p : 0;
		de = (cur[i].etime >= base_e) ? cur[i].etime - base_e : 0;
		rows[nout].idx = i;
		rows[nout].dtotal = dt;
		rows[nout].dp = dp;
		rows[nout].de = de;
		if (cur[i].idle) {
			sum_idle += dt;
		} else {
			sum += dt;
			sump += dp;
			sume += de;
		}
		/* process rollup skips idle */
		if (!cur[i].idle && dt > 0) {
			for (j = 0; j < nproc; j++) {
				if (procs[j].pid == cur[i].pid &&
				    strcmp(procs[j].proc, cur[i].proc) == 0) {
					procs[j].dtotal += dt;
					procs[j].dp += dp;
					procs[j].de += de;
					break;
				}
			}
			if (j == nproc && nproc < 256) {
				procs[nproc].pid = cur[i].pid;
				strlcpy(procs[nproc].proc, cur[i].proc, sizeof(procs[nproc].proc));
				procs[nproc].dtotal = dt;
				procs[nproc].dp = dp;
				procs[nproc].de = de;
				nproc++;
			}
		}
		nout++;
	}

	print_pct(mach_to_ms(sum), win_ms, busy, sizeof(busy));
	print_pct(mach_to_ms(sump), win_ms, pshare, sizeof(pshare));
	print_pct(mach_to_ms(sume), win_ms, eshare, sizeof(eshare));
	printf("tb375fc-cpuacct: t=%llus dt=%llums threads=%d busy=%s%% (P=%s%% E=%s%%) idle=%llums\n",
	    (unsigned long long)now_s, (unsigned long long)win_ms, ncur, busy, pshare, eshare,
	    (unsigned long long)mach_to_ms(sum_idle));

	qsort(rows, nout, sizeof(rows[0]), cmp_row);
	{
		uint32_t topn = acct_top;
		if (topn < 8) {
			topn = 8;
		}
		if (topn > 24) {
			topn = 24;
		}
		for (i = 0; i < nout && (uint32_t)i < topn; i++) {
			struct snap *s = &cur[rows[i].idx];
			uint64_t ms = mach_to_ms(rows[i].dtotal);
			uint64_t pms = mach_to_ms(rows[i].dp);
			uint64_t ems = mach_to_ms(rows[i].de);
			char sp[16], se[16], st[16];

			if (ms == 0 && i >= 8) {
				break;
			}
			print_pct(ms, win_ms, st, sizeof(st));
			print_pct(pms, win_ms, sp, sizeof(sp));
			print_pct(ems, win_ms, se, sizeof(se));
			printf("tb375fc-cpuacct: #%d %s%% P=%s%% E=%s%% last=cpu%d pid=%d %s tid=0x%llx \"%s\" %llums%s\n",
			    i + 1, st, sp, se, s->last_cpu, s->pid, s->proc,
			    (unsigned long long)s->tid, s->name,
			    (unsigned long long)ms, s->idle ? " idle" : "");
			if (!s->idle) {
				struct ustack *u = find_ustack(s->tid);
				if (u != NULL && u->n > 0) {
					char line[256];
					size_t used = 0;
					uint32_t f;

					used = (size_t)snprintf(line, sizeof(line),
					    "tb375fc-cpuacct: ustack tid=0x%llx n=%u err=%d pc=",
					    (unsigned long long)u->tid, u->n, u->err);
					for (f = 0; f < u->n && used + 20 < sizeof(line); f++) {
						int w = snprintf(line + used, sizeof(line) - used,
						    "%s0x%lx", f ? "," : "", (unsigned long)u->pc[f]);
						if (w < 0) {
							break;
						}
						used += (size_t)w;
					}
					printf("%s\n", line);
				} else if ((strcmp(s->proc, "backboardd") == 0 ||
				    strcmp(s->proc, "SpringBoard") == 0) &&
				    (u == NULL || u->n == 0)) {
					printf("tb375fc-cpuacct: ustack tid=0x%llx n=0 err=%d\n",
					    (unsigned long long)s->tid,
					    u != NULL ? u->err : -1);
				}
			}
		}
	}

	qsort(procs, nproc, sizeof(procs[0]), cmp_prow);
	for (i = 0; i < nproc && i < 8; i++) {
		char st[16], sp[16], se[16];
		uint64_t ms = mach_to_ms(procs[i].dtotal);

		if (ms == 0) {
			break;
		}
		print_pct(ms, win_ms, st, sizeof(st));
		print_pct(mach_to_ms(procs[i].dp), win_ms, sp, sizeof(sp));
		print_pct(mach_to_ms(procs[i].de), win_ms, se, sizeof(se));
		printf("tb375fc-cpuacct: proc pid=%d %s %s%% P=%s%% E=%s%% %llums\n",
		    procs[i].pid, procs[i].proc, st, sp, se, (unsigned long long)ms);
	}

	for (i = 0; i < NCPU; i++) {
		dump_cpu_samples(i, now_s);
	}

	memcpy(prev, cur, sizeof(cur[0]) * ncur);
	nprev = ncur;
}

static void
acct_thread(__unused void *arg, __unused wait_result_t w)
{
	uint64_t start, now, period_ms, last_dump, t0, win_ms, sec;

	acct_worker = 1;
	start = mach_absolute_time();
	/* wait until tbcpuacct_at, still sampling so the first window is not empty */
	samp_clear();
	for (;;) {
		if (acct_stop) {
			goto out;
		}
		now = mach_absolute_time();
		sec = mach_to_ms(now - start) / 1000ULL;
		if (sec >= acct_at) {
			break;
		}
		sample_cpus();
		uint32_t sms = tbcpuacct_ms;
		if (sms < 1) sms = 5;
		if (&tb_display_awake && &tb_lpm_quiet && !tb_display_awake && tb_lpm_quiet && sms < 250) sms = 250;
		if (sms > 5000) sms = 5000;
		IOSleep(sms);
	}
	/* first snapshot is the baseline; then one dump per period */
	last_dump = mach_absolute_time();
	take_snap();
	printf("tb375fc-cpuacct: t=%llus baseline threads=%d (period=%us top=%u)\n",
	    (unsigned long long)(mach_to_ms(last_dump - start) / 1000ULL), ncur,
	    acct_period, acct_top);
	memcpy(prev, cur, sizeof(cur[0]) * ncur);
	nprev = ncur;
	have_prev = 1;
	samp_clear();

	period_ms = (uint64_t)acct_period * 1000ULL;
	if (period_ms < 5000) {
		period_ms = 5000;
	}
	for (;;) {
		if (acct_stop) {
			goto out;
		}
		sample_cpus();
		now = mach_absolute_time();
		if (mach_to_ms(now - last_dump) >= period_ms) {
			t0 = last_dump;
			last_dump = now;
			win_ms = mach_to_ms(last_dump - t0);
			sec = mach_to_ms(last_dump - start) / 1000ULL;
			snapshot_and_dump(sec, win_ms);
			samp_clear();
		}
		uint32_t sms = tbcpuacct_ms;
		if (sms < 1) sms = 5;
		if (&tb_display_awake && &tb_lpm_quiet && !tb_display_awake && tb_lpm_quiet && sms < 250) sms = 250;
		if (sms > 5000) sms = 5000;
		IOSleep(sms);
	}
out:
	printf("tb375fc-cpuacct: stopped at %llus\n",
	    (unsigned long long)(mach_to_ms(mach_absolute_time() - start) / 1000ULL));
	acct_worker = 0;
}

void
tbcpuacct_stop(void)
{
	acct_stop = 1;
}

void
tbcpuacct_start(void)
{
	thread_t th;

	PE_parse_boot_argn("tbcpuacct", &acct_on, sizeof(acct_on));
	PE_parse_boot_argn("tbcpuacct_period", &acct_period, sizeof(acct_period));
	PE_parse_boot_argn("tbcpuacct_at", &acct_at, sizeof(acct_at));
	PE_parse_boot_argn("tbcpuacct_top", &acct_top, sizeof(acct_top));
	PE_parse_boot_argn("tbcpuacct_ustack", &acct_ustack, sizeof(acct_ustack));
	if (!acct_on) {
		printf("tb375fc-cpuacct: off\n");
		return;
	}
	if (acct_period < 5) {
		acct_period = 5;
	}
	if (acct_period > 60) {
		acct_period = 60;
	}
	if (acct_top < 8) {
		acct_top = 8;
	}
	if (acct_top > 24) {
		acct_top = 24;
	}
	printf("tb375fc-cpuacct: on period=%us at=%us top=%u ustack=%u\n",
	    acct_period, acct_at, acct_top, acct_ustack);
	if (kernel_thread_start_priority(acct_thread, NULL, MAXPRI_KERNEL - 2, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	} else {
		printf("tb375fc-cpuacct: thread refused\n");
	}
}

/* For the CPU load governor (tb375fc_dvfs.h, compiled in bsd/ where processor_t is opaque). */
int
tbcpu_idle_mach(uint64_t *idle, int n)
{
	int i;
	for (i = 0; i < n && i < MAX_SCHED_CPUS; i++) {
		processor_t p = processor_array[i];
		struct recount_usage u = { 0 };
		if (p == PROCESSOR_NULL) {
			break;
		}
		recount_processor_usage(&p->pr_recount, &u, &idle[i]);
	}
	return i;
}
