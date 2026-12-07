/*
 * Sample user PCs/backtraces of a process (default: backboardd) and map them
 * to dylibs via TASK_DYLD_INFO. Intended to run as root over SSH during a
 * resident long-load round.
 *
 *   tb375fc-usample [-p pid] [-n name] [-d duration_ms] [-i interval_us] [-o path]
 */
#include <mach/mach.h>
#include <mach/thread_act.h>
#include <mach/thread_status.h>
#include <mach/thread_info.h>
#include <mach-o/dyld_images.h>
#include <sys/sysctl.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_IMAGES 512
#define MAX_THREADS 256
#define DEPTH 5
#define MAX_SIGS 4096
#define NAME_LEN 96

struct image {
	uint64_t base;
	uint64_t end;
	char name[NAME_LEN];
};

struct frame_sig {
	uint64_t tid;
	char tname[64];
	uint64_t pc[DEPTH];
	uint32_t depth;
	uint32_t count;
};

static struct image images[MAX_IMAGES];
static int nimages;
static struct frame_sig sigs[MAX_SIGS];
static int nsigs;
static uint32_t samples_ok, samples_fail, thread_visits;
static char procname[64] = "backboardd";

static uint64_t
unpac(uint64_t p)
{
	return p & 0x0000ffffffffffffULL;
}

static int
read_buf(task_t task, uint64_t addr, void *dst, size_t n)
{
	vm_size_t got = 0;
	kern_return_t kr = vm_read_overwrite(task, (vm_address_t)addr, n, (vm_address_t)dst, &got);
	return (kr == KERN_SUCCESS && got == n) ? 0 : -1;
}

static int
read_string(task_t task, uint64_t addr, char *dst, size_t n)
{
	size_t i;
	if (n == 0) return -1;
	dst[0] = 0;
	for (i = 0; i + 1 < n; i += 64) {
		char chunk[64];
		size_t want = (n - 1 - i) < sizeof(chunk) ? (n - 1 - i) : sizeof(chunk);
		if (read_buf(task, addr + i, chunk, want) != 0) {
			if (i == 0) return -1;
			break;
		}
		memcpy(dst + i, chunk, want);
		dst[i + want] = 0;
		if (memchr(chunk, 0, want)) return 0;
	}
	dst[n - 1] = 0;
	return 0;
}

static const char *
basename_of(const char *path)
{
	const char *s = strrchr(path, '/');
	return s ? s + 1 : path;
}

static int
load_images(task_t task)
{
	struct task_dyld_info info;
	mach_msg_type_number_t count = TASK_DYLD_INFO_COUNT;
	struct dyld_all_image_infos infos;
	uint32_t i, n;

	nimages = 0;
	if (task_info(task, TASK_DYLD_INFO, (task_info_t)&info, &count) != KERN_SUCCESS)
		return -1;
	if (info.all_image_info_addr == 0 || info.all_image_info_size < sizeof(infos))
		return -1;
	if (read_buf(task, info.all_image_info_addr, &infos, sizeof(infos)) != 0)
		return -1;
	n = infos.infoArrayCount;
	if (n > MAX_IMAGES) n = MAX_IMAGES;
	if (infos.infoArray == NULL || n == 0)
		return -1;
	for (i = 0; i < n; i++) {
		struct dyld_image_info im;
		uint64_t slot = (uint64_t)(uintptr_t)infos.infoArray + (uint64_t)i * sizeof(im);
		char path[512];
		if (read_buf(task, slot, &im, sizeof(im)) != 0)
			continue;
		if (read_string(task, (uint64_t)(uintptr_t)im.imageFilePath, path, sizeof(path)) != 0)
			strlcpy(path, "?", sizeof(path));
		images[nimages].base = unpac((uint64_t)(uintptr_t)im.imageLoadAddress);
		images[nimages].end = 0;
		strlcpy(images[nimages].name, basename_of(path), sizeof(images[nimages].name));
		nimages++;
	}
	/* sort by base, then set end from next base (or +64 MiB cap) */
	for (i = 0; i < (uint32_t)nimages; i++) {
		uint32_t j, best = i;
		for (j = i + 1; j < (uint32_t)nimages; j++)
			if (images[j].base < images[best].base) best = j;
		if (best != i) {
			struct image tmp = images[i];
			images[i] = images[best];
			images[best] = tmp;
		}
	}
	for (i = 0; i < (uint32_t)nimages; i++) {
		uint64_t nxt = (i + 1 < (uint32_t)nimages) ? images[i + 1].base : images[i].base + (64ull << 20);
		if (nxt <= images[i].base) nxt = images[i].base + (64ull << 20);
		images[i].end = nxt;
	}
	return nimages;
}

static const struct image *
lookup_pc(uint64_t pc)
{
	int lo = 0, hi = nimages - 1;
	pc = unpac(pc);
	if (pc < 0x1000) return NULL;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		if (pc < images[mid].base) hi = mid - 1;
		else if (pc >= images[mid].end) lo = mid + 1;
		else return &images[mid];
	}
	return NULL;
}

static void
fmt_frame(uint64_t pc, char *out, size_t n)
{
	const struct image *im = lookup_pc(pc);
	pc = unpac(pc);
	if (im)
		snprintf(out, n, "%s+0x%llx", im->name, (unsigned long long)(pc - im->base));
	else
		snprintf(out, n, "0x%llx", (unsigned long long)pc);
}

static int
find_pid(const char *name, int want_pid)
{
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0 };
	size_t len = 0;
	struct kinfo_proc *kp;
	int i, n, pid = -1;

	if (want_pid > 0) return want_pid;
	if (sysctl(mib, 3, NULL, &len, NULL, 0) != 0) return -1;
	len += 16 * sizeof(*kp);
	kp = calloc(1, len);
	if (!kp) return -1;
	if (sysctl(mib, 3, kp, &len, NULL, 0) != 0) { free(kp); return -1; }
	n = (int)(len / sizeof(*kp));
	for (i = 0; i < n; i++) {
		if (strcmp(kp[i].kp_proc.p_comm, name) == 0) {
			pid = kp[i].kp_proc.p_pid;
			break;
		}
	}
	free(kp);
	return pid;
}

static task_t
task_from_pid(int pid)
{
	task_t task = MACH_PORT_NULL;
	if (task_for_pid(mach_task_self(), pid, &task) == KERN_SUCCESS)
		return task;
	/* Fallback: walk processor set tasks (may work when task_for_pid is refused). */
	processor_set_name_t set_name = MACH_PORT_NULL;
	processor_set_t set = MACH_PORT_NULL;
	task_array_t list = NULL;
	mach_msg_type_number_t n = 0, i;
	if (processor_set_default(mach_host_self(), &set_name) != KERN_SUCCESS)
		return MACH_PORT_NULL;
	if (host_processor_set_priv(mach_host_self(), set_name, &set) != KERN_SUCCESS) {
		mach_port_deallocate(mach_task_self(), set_name);
		return MACH_PORT_NULL;
	}
	if (processor_set_tasks(set, &list, &n) == KERN_SUCCESS) {
		for (i = 0; i < n; i++) {
			int p = -1;
			if (pid_for_task(list[i], &p) == KERN_SUCCESS && p == pid)
				task = list[i];
			else
				mach_port_deallocate(mach_task_self(), list[i]);
		}
		vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof(list[0]));
	}
	mach_port_deallocate(mach_task_self(), set);
	mach_port_deallocate(mach_task_self(), set_name);
	return task;
}

static uint32_t
walk_frames(task_t task, const arm_thread_state64_t *st, uint64_t *pcs, uint32_t max)
{
	uint32_t n = 0;
	uint64_t pc = unpac(st->__pc);
	uint64_t lr = unpac(st->__lr);
	uint64_t fp = unpac(st->__fp);
	uint64_t last_fp = 0;
	if (max == 0) return 0;
	pcs[n++] = pc;
	if (n < max && lr && lr != pc) pcs[n++] = lr;
	while (n < max && fp && fp != last_fp && (fp & 0xf) == 0 && fp > 0x1000) {
		uint64_t pair[2];
		if (read_buf(task, fp, pair, sizeof(pair)) != 0) break;
		last_fp = fp;
		fp = unpac(pair[0]);
		if (unpac(pair[1]) && n < max) pcs[n++] = unpac(pair[1]);
		if (fp <= last_fp) break;
	}
	return n;
}

static void
add_sig(uint64_t tid, const char *tname, const uint64_t *pcs, uint32_t depth)
{
	int i, j;
	for (i = 0; i < nsigs; i++) {
		if (sigs[i].tid != tid || sigs[i].depth != depth) continue;
		for (j = 0; j < (int)depth; j++)
			if (sigs[i].pc[j] != pcs[j]) break;
		if (j == (int)depth) { sigs[i].count++; return; }
	}
	if (nsigs >= MAX_SIGS) return;
	sigs[nsigs].tid = tid;
	sigs[nsigs].depth = depth;
	sigs[nsigs].count = 1;
	strlcpy(sigs[nsigs].tname, tname ? tname : "", sizeof(sigs[nsigs].tname));
	for (j = 0; j < (int)depth; j++) sigs[nsigs].pc[j] = pcs[j];
	nsigs++;
}

static void
sample_once(task_t task)
{
	thread_act_array_t list = NULL;
	mach_msg_type_number_t n = 0, i;
	if (task_threads(task, &list, &n) != KERN_SUCCESS) {
		samples_fail++;
		return;
	}
	if (n > MAX_THREADS) n = MAX_THREADS;
	for (i = 0; i < n; i++) {
		arm_thread_state64_t st;
		mach_msg_type_number_t sc = ARM_THREAD_STATE64_COUNT;
		thread_extended_info_data_t ext;
		mach_msg_type_number_t ec = THREAD_EXTENDED_INFO_COUNT;
		thread_identifier_info_data_t ident;
		mach_msg_type_number_t ic = THREAD_IDENTIFIER_INFO_COUNT;
		uint64_t tid = 0, pcs[DEPTH];
		uint32_t depth;
		char tname[64] = "";

		thread_visits++;
		if (thread_get_state(list[i], ARM_THREAD_STATE64, (thread_state_t)&st, &sc) != KERN_SUCCESS) {
			mach_port_deallocate(mach_task_self(), list[i]);
			continue;
		}
		if (thread_info(list[i], THREAD_IDENTIFIER_INFO, (thread_info_t)&ident, &ic) == KERN_SUCCESS)
			tid = ident.thread_id;
		if (thread_info(list[i], THREAD_EXTENDED_INFO, (thread_info_t)&ext, &ec) == KERN_SUCCESS)
			strlcpy(tname, ext.pth_name, sizeof(tname));
		depth = walk_frames(task, &st, pcs, DEPTH);
		if (depth > 0) {
			samples_ok++;
			add_sig(tid, tname, pcs, depth);
		}
		mach_port_deallocate(mach_task_self(), list[i]);
	}
	vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof(list[0]));
}

static int
cmp_sig(const void *a, const void *b)
{
	const struct frame_sig *x = a, *y = b;
	if (x->tid != y->tid) return (x->tid > y->tid) ? 1 : -1;
	if (x->count != y->count) return (x->count > y->count) ? -1 : 1;
	return 0;
}

static void
report(FILE *out, int pid, unsigned duration_ms, unsigned interval_us)
{
	int i, j;
	uint64_t cur_tid = (uint64_t)-1;
	uint32_t tcount = 0, printed = 0;
	struct dylib_tot { char name[NAME_LEN]; uint32_t count; } dylibs[MAX_IMAGES + 1];
	int ndylibs = 0;

	memset(dylibs, 0, sizeof(dylibs));
	fprintf(out, "tb375fc-usample pid=%d name=%s duration_ms=%u interval_us=%u images=%d\n",
	    pid, procname, duration_ms, interval_us, nimages);
	fprintf(out, "samples_ok=%u samples_fail=%u thread_visits=%u unique_sigs=%d\n",
	    samples_ok, samples_fail, thread_visits, nsigs);
	fprintf(out, "images:\n");
	for (i = 0; i < nimages; i++)
		fprintf(out, "  %s base=0x%llx\n", images[i].name, (unsigned long long)images[i].base);

	qsort(sigs, nsigs, sizeof(sigs[0]), cmp_sig);
	for (i = 0; i < nsigs; i++) {
		if (sigs[i].tid != cur_tid) {
			cur_tid = sigs[i].tid;
			tcount = 0;
			printed = 0;
			for (j = i; j < nsigs && sigs[j].tid == cur_tid; j++) tcount += sigs[j].count;
			fprintf(out, "thread tid=0x%llx name=\"%s\" samples=%u\n",
			    (unsigned long long)cur_tid, sigs[i].tname, tcount);
		}
		if (printed < 8) {
			double pct = tcount ? (100.0 * sigs[i].count / tcount) : 0;
			fprintf(out, "  %5.1f%% (%u)", pct, sigs[i].count);
			for (j = 0; j < (int)sigs[i].depth; j++) {
				char f[160];
				fmt_frame(sigs[i].pc[j], f, sizeof(f));
				fprintf(out, " %s", f);
			}
			fprintf(out, "\n");
			printed++;
		}
		if (sigs[i].depth > 0) {
			const struct image *im = lookup_pc(sigs[i].pc[0]);
			const char *nm = im ? im->name : "?unknown";
			int k;
			for (k = 0; k < ndylibs; k++)
				if (strcmp(dylibs[k].name, nm) == 0) { dylibs[k].count += sigs[i].count; break; }
			if (k == ndylibs && ndylibs < (int)(sizeof(dylibs)/sizeof(dylibs[0]))) {
				strlcpy(dylibs[ndylibs].name, nm, sizeof(dylibs[0].name));
				dylibs[ndylibs].count = sigs[i].count;
				ndylibs++;
			}
		}
	}
	/* sort dylib totals */
	for (i = 0; i < ndylibs; i++) {
		int best = i, k;
		for (k = i + 1; k < ndylibs; k++)
			if (dylibs[k].count > dylibs[best].count) best = k;
		if (best != i) {
			struct dylib_tot tmp = dylibs[i];
			dylibs[i] = dylibs[best];
			dylibs[best] = tmp;
		}
	}
	fprintf(out, "dylib leaf (all threads, weighted by sample):\n");
	for (i = 0; i < ndylibs; i++) {
		double pct = samples_ok ? (100.0 * dylibs[i].count / samples_ok) : 0;
		fprintf(out, "  %5.1f%% (%u) %s\n", pct, dylibs[i].count, dylibs[i].name);
	}
	fflush(out);
}

static void
usage(const char *a)
{
	fprintf(stderr, "usage: %s [-p pid] [-n name] [-d duration_ms] [-i interval_us] [-o path]\n", a);
}

int
main(int argc, char **argv)
{
	int opt, pid, want_pid = -1;
	unsigned duration_ms = 8000, interval_us = 5000;
	const char *outpath = NULL;
	FILE *out = stdout;
	task_t task;
	struct timespec ts;
	unsigned elapsed = 0;

	while ((opt = getopt(argc, argv, "p:n:d:i:o:h")) != -1) {
		switch (opt) {
		case 'p': want_pid = atoi(optarg); break;
		case 'n': strlcpy(procname, optarg, sizeof(procname)); break;
		case 'd': duration_ms = (unsigned)atoi(optarg); break;
		case 'i': interval_us = (unsigned)atoi(optarg); break;
		case 'o': outpath = optarg; break;
		default: usage(argv[0]); return 2;
		}
	}
	pid = find_pid(procname, want_pid);
	if (pid <= 0) {
		fprintf(stderr, "tb375fc-usample: process %s not found\n", procname);
		return 1;
	}
	task = task_from_pid(pid);
	if (task == MACH_PORT_NULL) {
		fprintf(stderr, "tb375fc-usample: cannot get task port for pid %d (tfp=%d errno=%d)\n",
		    pid, KERN_FAILURE, errno);
		return 1;
	}
	if (load_images(task) <= 0)
		fprintf(stderr, "tb375fc-usample: warning: dyld image list empty or unreadable\n");
	if (outpath) {
		out = fopen(outpath, "w");
		if (!out) { perror(outpath); return 1; }
	}
	ts.tv_sec = interval_us / 1000000;
	ts.tv_nsec = (long)(interval_us % 1000000) * 1000L;
	while (elapsed < duration_ms) {
		sample_once(task);
		nanosleep(&ts, NULL);
		elapsed += interval_us / 1000;
		if ((elapsed / 2000) != ((elapsed - interval_us / 1000) / 2000))
			load_images(task); /* refresh maps every ~2 s */
	}
	report(out, pid, duration_ms, interval_us);
	if (out != stdout) fclose(out);
	mach_port_deallocate(mach_task_self(), task);
	return 0;
}
