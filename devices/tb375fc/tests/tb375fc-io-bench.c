/*
 * Portable direct-IO UFS benchmark for Linux/Android (O_DIRECT) and iPadOS/Darwin (F_NOCACHE).
 * Usage:
 *   tb375fc-io-bench <test_file_path> [size_mb=128]
 *   tb375fc-io-bench --ro <raw_block_path> [size_mb=128]
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#include <time.h>
#include <unistd.h>

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void *alloc_aligned(size_t sz) {
    void *p = NULL;
    if (posix_memalign(&p, 4096, sz) != 0) return NULL;
    memset(p, 0x5a, sz);
    return p;
}

static int open_direct(const char *path, int flags, int mode) {
#ifdef __APPLE__
    int fd = open(path, flags, mode);
    if (fd >= 0) {
        if (fcntl(fd, F_NOCACHE, 1) < 0) {
            perror("F_NOCACHE");
        }
    }
    return fd;
#else
    return open(path, flags | O_DIRECT, mode);
#endif
}

static void bench_seq(int fd, int is_write, size_t bs, size_t total_bytes, const char *label) {
    uint8_t *buf = alloc_aligned(bs);
    if (!buf) { fprintf(stderr, "%s: oom\n", label); return; }
    if (is_write) {
        for (size_t i = 0; i < bs; i += 4096) buf[i] = (uint8_t)(i >> 12);
    }
    uint64_t t0 = now_ns();
    size_t done = 0;
    while (done < total_bytes) {
        size_t chunk = total_bytes - done < bs ? total_bytes - done : bs;
        ssize_t r = is_write ? pwrite(fd, buf, chunk, (off_t)done)
                             : pread(fd, buf, chunk, (off_t)done);
        if (r != (ssize_t)chunk) {
            fprintf(stderr, "%s: io failed at %zu r=%zd errno=%d (%s)\n",
                    label, done, r, errno, strerror(errno));
            free(buf);
            return;
        }
        done += (size_t)r;
    }
    uint64_t t_io = now_ns();
    if (is_write) fsync(fd);
    uint64_t t_end = now_ns();
    double sec_io = (double)(t_io - t0) / 1e9;
    double sec_tot = (double)(t_end - t0) / 1e9;
    double mb = (double)done / (1024.0 * 1024.0);
    if (is_write) {
        printf("  %-22s %6.1f MiB  io=%6.1f MiB/s  +fsync=%6.1f MiB/s  (%.1f ms, fsync %.1f ms)\n",
               label, mb, mb / sec_io, mb / sec_tot, sec_tot * 1000.0,
               (double)(t_end - t_io) / 1e6);
    } else {
        printf("  %-22s %6.1f MiB  %6.1f MiB/s  (%.1f ms)\n",
               label, mb, mb / sec_io, sec_io * 1000.0);
    }
    fflush(stdout);
    free(buf);
}

struct rand_arg {
    int fd;
    int is_write;
    size_t bs;
    uint64_t nblocks;
    uint64_t seed;
    uint64_t stop_ns;
    uint64_t ops;
    uint64_t lat_sum_ns;
    uint64_t lat_max_ns;
    int err;
};

static uint64_t xorshift64(uint64_t *s) {
    uint64_t x = *s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static void *rand_worker(void *p) {
    struct rand_arg *a = (struct rand_arg *)p;
    uint8_t *buf = alloc_aligned(a->bs);
    if (!buf) { a->err = ENOMEM; return NULL; }
    uint64_t s = a->seed ? a->seed : 0x123456789abcdefULL;
    uint64_t ops = 0, sum = 0, mx = 0;
    while (now_ns() < a->stop_ns) {
        uint64_t blk = xorshift64(&s) % a->nblocks;
        off_t off = (off_t)(blk * a->bs);
        uint64_t t0 = now_ns();
        ssize_t r = a->is_write ? pwrite(a->fd, buf, a->bs, off)
                                : pread(a->fd, buf, a->bs, off);
        uint64_t dt = now_ns() - t0;
        if (r != (ssize_t)a->bs) { a->err = errno ? errno : EIO; break; }
        ops++;
        sum += dt;
        if (dt > mx) mx = dt;
    }
    a->ops = ops;
    a->lat_sum_ns = sum;
    a->lat_max_ns = mx;
    free(buf);
    return NULL;
}

static void bench_rand(int fd, int is_write, size_t bs, size_t file_bytes, int threads, double dur_s, const char *label) {
    pthread_t th[32];
    struct rand_arg args[32];
    if (threads > 32) threads = 32;
    uint64_t nblocks = file_bytes / bs;
    uint64_t t0 = now_ns();
    uint64_t stop = t0 + (uint64_t)(dur_s * 1e9);
    for (int i = 0; i < threads; i++) {
        memset(&args[i], 0, sizeof(args[i]));
        args[i].fd = fd;
        args[i].is_write = is_write;
        args[i].bs = bs;
        args[i].nblocks = nblocks;
        args[i].seed = 0x9e3779b97f4a7c15ULL * (uint64_t)(i + 1) ^ t0;
        args[i].stop_ns = stop;
        pthread_create(&th[i], NULL, rand_worker, &args[i]);
    }
    uint64_t total_ops = 0, total_lat = 0, max_lat = 0;
    int err = 0;
    for (int i = 0; i < threads; i++) {
        pthread_join(th[i], NULL);
        total_ops += args[i].ops;
        total_lat += args[i].lat_sum_ns;
        if (args[i].lat_max_ns > max_lat) max_lat = args[i].lat_max_ns;
        if (args[i].err && !err) err = args[i].err;
    }
    uint64_t t_io = now_ns();
    if (is_write) fsync(fd);
    uint64_t t_end = now_ns();
    double sec = (double)(t_io - t0) / 1e9;
    double iops = (double)total_ops / sec;
    double mbps = ((double)total_ops * (double)bs) / (1024.0 * 1024.0) / sec;
    double avg_us = total_ops ? (double)total_lat / (double)total_ops / 1000.0 : 0.0;
    double max_ms = (double)max_lat / 1e6;
    printf("  %-22s qd=%2d  %8.0f IOPS  %6.1f MiB/s  avg=%6.1f us  max=%5.1f ms%s%s\n",
           label, threads, iops, mbps, avg_us, max_ms,
           is_write ? "" : "", err ? " [ERR]" : "");
    if (is_write) {
        double fsync_ms = (double)(t_end - t_io) / 1e6;
        double tot_sec = (double)(t_end - t0) / 1e9;
        printf("    (+fsync %.1f ms -> effective %.0f IOPS / %.1f MiB/s)\n",
               fsync_ms, (double)total_ops / tot_sec,
               ((double)total_ops * (double)bs) / (1024.0 * 1024.0) / tot_sec);
    }
    fflush(stdout);
}

#ifdef __APPLE__
static void dump_sysctl_str(const char *name) {
    char buf[512];
    size_t len = sizeof(buf) - 1;
    if (sysctlbyname(name, buf, &len, NULL, 0) == 0) {
        buf[len] = 0;
        printf("  %s: %s\n", name, buf);
    } else {
        printf("  %s: err=%d\n", name, errno);
    }
}
static void set_sysctl_u32(const char *kv) {
    char name[128];
    const char *eq = strchr(kv, '=');
    if (!eq || (size_t)(eq - kv) >= sizeof(name)) return;
    memcpy(name, kv, (size_t)(eq - kv));
    name[eq - kv] = 0;
    uint32_t v = (uint32_t)strtoul(eq + 1, NULL, 0);
    if (sysctlbyname(name, NULL, NULL, &v, sizeof(v)) == 0)
        printf("  set %s = %u (0x%x)\n", name, v, v);
    else
        printf("  set %s FAILED errno=%d\n", name, errno);
}
#endif

int main(int argc, char **argv) {
    int ro = 0;
    int quick_rand = 0;
    int argi = 1;
    while (argi < argc && argv[argi][0] == '-') {
        if (strcmp(argv[argi], "--ro") == 0) { ro = 1; argi++; }
        else if (strcmp(argv[argi], "--rand-only") == 0) { quick_rand = 1; argi++; }
#ifdef __APPLE__
        else if (strcmp(argv[argi], "--stat") == 0) {
            dump_sysctl_str("kern.tbufs_stat");
            dump_sysctl_str("kern.tbufs_hib_stat");
            argi++;
            if (argi >= argc) return 0;
        } else if (strcmp(argv[argi], "--set") == 0 && argi + 1 < argc) {
            set_sysctl_u32(argv[argi + 1]);
            argi += 2;
            if (argi >= argc) return 0;
        }
#endif
        else break;
    }
    if (argi >= argc) {
        fprintf(stderr, "Usage: %s [--ro] [--rand-only] [--stat] [--set k=v] <path> [size_mb=128]\n", argv[0]);
        return 1;
    }
    const char *path = argv[argi];
    size_t size_mb = (argi + 1 < argc) ? (size_t)atoi(argv[argi + 1]) : 128;
    if (size_mb < 16) size_mb = 16;
    size_t total = size_mb * 1024ULL * 1024ULL;

    printf("=== tb375fc-io-bench path=%s ro=%d size=%zuMiB ===\n", path, ro, size_mb);
    int fd;
    if (ro) {
        fd = open_direct(path, O_RDONLY, 0);
        if (fd < 0) { perror("open ro"); return 1; }
    } else {
        fd = open_direct(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
        if (fd < 0) { perror("open rw"); return 1; }
        bench_seq(fd, 1, 1024 * 1024, total, "seq-write-1M");
        if (!quick_rand) {
            bench_seq(fd, 1, 256 * 1024, total, "seq-write-256K");
            bench_seq(fd, 1, 64 * 1024, total / 2, "seq-write-64K");
        }
    }
    if (!quick_rand) {
        bench_seq(fd, 0, 4 * 1024 * 1024, total, "seq-read-4M");
        bench_seq(fd, 0, 1024 * 1024, total, "seq-read-1M");
        bench_seq(fd, 0, 256 * 1024, total, "seq-read-256K");
        bench_seq(fd, 0, 64 * 1024, total / 2, "seq-read-64K");
    }
    bench_rand(fd, 0, 4096, total, 1, 2.0, "rand-read-4K-qd1");
    bench_rand(fd, 0, 4096, total, 8, 2.0, "rand-read-4K-qd8");
    bench_rand(fd, 0, 4096, total, 16, 2.0, "rand-read-4K-qd16");
    if (!ro) {
        bench_rand(fd, 1, 4096, total, 1, 2.0, "rand-write-4K-qd1");
        bench_rand(fd, 1, 4096, total, 8, 2.0, "rand-write-4K-qd8");
        bench_rand(fd, 1, 4096, total, 16, 2.0, "rand-write-4K-qd16");
    }
    close(fd);
    if (!ro) unlink(path);
    return 0;
}
