/* Real CSF regression: another process rewrites a read-only imported file's
 * command stream between submissions. The GPU must execute the new STORE.
 * The second half replaces the original user VA, checking object identity.
 * CS instructions follow ken-mali/Mali.cpp::testProgram (v10/v11 CSF). */
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mali_uapi.h"

static io_connect_t conn;
static void call(unsigned op, const void *in, size_t insz, void *out, size_t outsz) {
    size_t n = outsz;
    kern_return_t kr = IOConnectCallStructMethod(conn, op, in, insz, out, out ? &n : NULL);
    if (kr) { fprintf(stderr, "FAIL selector=%u kr=%#x\n", op, kr); exit(2); }
}
#define BOTH(op,i,o) call(op,&(i),sizeof(i),&(o),sizeof(o))
#define IN(op,i) call(op,&(i),sizeof(i),NULL,0)
static void program(int fd, uint32_t value) {
    const uint64_t code[8] = {
        (23ull<<56)|3, (1ull<<56)|0x30000000,
        (2ull<<56)|(2ull<<48)|value, (2ull<<56)|(3ull<<48)|~value,
        (21ull<<56)|(2ull<<48)|(3ull<<16), (3ull<<56)|(1ull<<16), 0, 0};
    if (pwrite(fd, code, sizeof(code), 0) != sizeof(code)) _exit(3);
}
static uint64_t idle_max_us;
static void mirror_wait(volatile uint64_t *mirror, uint32_t value) {
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    uint64_t start = mach_absolute_time(), us;
    for (;;) {
        __asm__ volatile("dsb sy" ::: "memory");
        us = (mach_absolute_time()-start)*tb.numer/tb.denom/1000;
        if (mirror[2] == ((2ull<<56)|(2ull<<48)|value) &&
            mirror[3] == ((2ull<<56)|(3ull<<48)|(uint32_t)~value)) break;
        if (us > 250000) {
            printf("FAIL no-submit mirror catch-up GPU-copy=%#llx expected=%#x age_us=%llu\n",
                mirror[2], value, us);
            exit(14);
        }
        usleep(500);
    }
    if (us > idle_max_us) idle_max_us = us;
}
int main(void) {
    setbuf(stdout, NULL);
    char path[] = "/var/tmp/tb-host-file-XXXXXX";
    int fd = mkstemp(path);
    size_t bytes = vm_page_size;
    if (fd < 0 || ftruncate(fd, bytes)) return 1;
    unlink(path);
    program(fd, 0x12340000);
    void *source = mmap(NULL, bytes, PROT_READ, MAP_SHARED, fd, 0);
    if (source == MAP_FAILED) return 1;
    io_service_t svc = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching(MALI_SERVICE));
    if (!svc || IOServiceOpen(svc, mach_task_self(), 0, &conn)) return 1;
    IOObjectRelease(svc);
    struct mali_dev_info info;
    call(MALI_DEV_QUERY, NULL, 0, &info, sizeof(info));
    struct mali_vm_create_in vi = {0};
    struct mali_vm_create_out vm;
    BOTH(MALI_VM_CREATE, vi, vm);
    struct mali_bo_create_host_in hi = {(uint64_t)source, bytes, 0, 0};
    struct mali_bo_create_out code, data;
    BOTH(MALI_BO_CREATE_HOST, hi, code);
    struct mali_bo_create_in bi = {bytes, 0, 0};
    BOTH(MALI_BO_CREATE, bi, data);
    mach_vm_address_t addr = 0;
    mach_vm_size_t length = 0;
    if (IOConnectMapMemory64(conn, data.handle, mach_task_self(), &addr, &length,
        kIOMapAnywhere | kIOMapWriteCombineCache)) return 1;
    volatile uint32_t *result = (volatile uint32_t *)addr;
    struct mali_vm_bind_in bind = {vm.vm,MALI_BIND_MAP,code.handle,MALI_BIND_READONLY|MALI_BIND_UNCACHED,0,0x20000000,bytes};
    IN(MALI_VM_BIND, bind);
    bind = (struct mali_vm_bind_in){vm.vm,MALI_BIND_MAP,data.handle,MALI_BIND_UNCACHED,0,0x30000000,bytes};
    IN(MALI_VM_BIND, bind);
    struct mali_group_create_in gi = {0};
    gi.vm = vm.vm; gi.queue_count = 2; gi.ring_size[0] = gi.ring_size[1] = 4096;
    gi.compute_core_mask = gi.fragment_core_mask = info.shader_present;
    gi.tiler_core_mask = info.tiler_present;
    gi.max_compute_cores = gi.max_fragment_cores = __builtin_popcountll(info.shader_present);
    gi.max_tiler_cores = __builtin_popcountll(info.tiler_present);
    struct mali_group_create_out group;
    BOTH(MALI_GROUP_CREATE, gi, group);
    /* Map the actual GPU mirror, then perform NO driver calls between a
     * rewrite and its readback: a later submit must not hide missing work. */
    mach_vm_address_t mirror_addr = 0;
    mach_vm_size_t mirror_length = 0;
    if (IOConnectMapMemory64(conn, code.handle, mach_task_self(), &mirror_addr,
        &mirror_length, kIOMapAnywhere | kIOMapWriteCombineCache | kIOMapReadOnly)) return 14;
    volatile uint64_t *mirror = (volatile uint64_t *)mirror_addr;
    for (unsigned i=0; i<16; ++i) {
        uint32_t value = 0x50300000 + i;
        program(fd, value);
        mirror_wait(mirror, value);
    }
    printf("PASS 16 no-submit file updates max_catchup_us=%llu\n", idle_max_us);
    for (unsigned i=0; i<32; ++i) {
        if (i == 16) {
            if (mmap(source, bytes, PROT_READ|PROT_WRITE, MAP_FIXED|MAP_PRIVATE|MAP_ANON, -1, 0) != source) return 4;
            memset(source, 0, bytes);
        }
        uint32_t value = 0x50400000 + i;
        pid_t writer = fork();
        if (writer < 0) return 5;
        if (!writer) { program(fd, value); _exit(0); }
        int status;
        if (waitpid(writer, &status, 0) != writer || status) return 5;
        result[0] = result[1] = 0;
        __asm__ volatile("dsb sy" ::: "memory");
        struct mali_group_submit_in si = {group.group,0,0x20000000,64,0};
        struct mali_group_submit_out submitted;
        BOTH(MALI_GROUP_SUBMIT, si, submitted);
        struct mali_fence_wait_in wi = {group.group,0,submitted.seqno,2000000};
        struct mali_fence_wait_out done;
        BOTH(MALI_FENCE_WAIT, wi, done);
        __asm__ volatile("dsb sy" ::: "memory");
        if (!done.signaled || result[0] != value || result[1] != (uint32_t)~value) {
            printf("FAIL file refresh iteration=%u signaled=%u GPU=%#x/%#x expected=%#x/%#x\n",
                i,done.signaled,result[0],result[1],value,(uint32_t)~value);
            return 6;
        }
    }
    /* A writable alias created AFTER import must also invalidate the mirror,
     * even with no VNOP_WRITE. The original source VA is anonymous by now. */
    uint64_t *alias = mmap(NULL, bytes, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0);
    if (alias == MAP_FAILED) return 7;
    for (unsigned i=0; i<16; ++i) {
        uint32_t value = 0x60700000 + i;
        alias[2] = (2ull<<56)|(2ull<<48)|value;
        alias[3] = (2ull<<56)|(3ull<<48)|~value;
        __asm__ volatile("dsb sy" ::: "memory");
        struct mali_group_submit_in si = {group.group,0,0x20000000,64,0};
        struct mali_group_submit_out submitted;
        BOTH(MALI_GROUP_SUBMIT, si, submitted);
        struct mali_fence_wait_in wi = {group.group,0,submitted.seqno,2000000};
        struct mali_fence_wait_out done;
        BOTH(MALI_FENCE_WAIT, wi, done);
        if (!done.signaled || result[0] != value || result[1] != (uint32_t)~value) {
            printf("FAIL mapped writer iteration=%u GPU=%#x expected=%#x\n", i,result[0],value);
            return 8;
        }
    }
    munmap(alias, bytes);
    /* Real wait-before-signal across batches, not ABI2 continuation. Queue 0
     * executes a file mirror and blocks on a GPU sync. After a file rewrite,
     * this same CPU thread must be able to submit queue 1's signal promptly.
     * The busy reader keeps its published input; an idle submit catches up.
     * CS SYNC_WAIT32/SET32 layouts: mesa-panfrost v10.xml (also v11). */
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    uint64_t max_us = 0;
    for (unsigned i=0; i<16; ++i) {
        uint32_t old = 0x70800000 + i, next = 0x70900000 + i;
        result[0] = result[1] = result[0x600/4] = 0;
        uint64_t blocked[16] = {
            (1ull<<56)|0x30000600, (2ull<<56)|(2ull<<48),
            (39ull<<56)|(2ull<<32)|(1ull<<28), /* sync > r2=0 */
            (23ull<<56)|3, (1ull<<56)|0x30000000,
            (2ull<<56)|(2ull<<48)|old, (2ull<<56)|(3ull<<48)|~old,
            (21ull<<56)|(2ull<<48)|(3ull<<16), (3ull<<56)|(1ull<<16)};
        if (pwrite(fd, blocked, sizeof(blocked), 0) != sizeof(blocked)) return 9;
        struct mali_group_submit_in si = {group.group,0,0x20000000,sizeof(blocked),0};
        struct mali_group_submit_out waiting, signal;
        BOTH(MALI_GROUP_SUBMIT, si, waiting);
        usleep(2000); /* let queue 0 reach its sync wait */
        program(fd, next);
        usleep(40000); /* several independent worker ticks while GPU is busy */
        if (mirror[5] != ((2ull<<56)|(2ull<<48)|old)) {
            puts("FAIL worker overwrote a busy GPU mirror"); return 15;
        }
        volatile uint64_t *sig = (volatile uint64_t *)((char *)result + 0x800);
        const uint64_t signal_code[8] = {
            (1ull<<56)|0x30000600, (2ull<<56)|(2ull<<48)|1,
            (38ull<<56)|(2ull<<32), /* system scope */ (3ull<<56)|(1ull<<16)};
        for (unsigned j=0; j<8; ++j) sig[j] = signal_code[j];
        __asm__ volatile("dsb sy" ::: "memory");
        si = (struct mali_group_submit_in){group.group,1,0x30000800,64,0};
        uint64_t start = mach_absolute_time();
        BOTH(MALI_GROUP_SUBMIT, si, signal);
        uint64_t us = (mach_absolute_time()-start)*tb.numer/tb.denom/1000;
        if (us > max_us) max_us = us;
        if (us > 100000) { printf("FAIL cross-batch submit blocked %llu us\n", us); return 10; }
        struct mali_fence_wait_out done;
        struct mali_fence_wait_in wi = {group.group,1,signal.seqno,2000000};
        BOTH(MALI_FENCE_WAIT, wi, done);
        if (!done.signaled) return 11;
        wi = (struct mali_fence_wait_in){group.group,0,waiting.seqno,2000000};
        BOTH(MALI_FENCE_WAIT, wi, done);
        if (!done.signaled || result[0] != old || result[1] != (uint32_t)~old) {
            printf("FAIL busy mirror changed iteration=%u GPU=%#x expected=%#x\n",i,result[0],old);
            return 12;
        }
        /* The completion must permit autonomous publication: no submission
         * is allowed to trigger this check's catch-up. */
        mirror_wait(mirror, next);
        si = (struct mali_group_submit_in){group.group,0,0x20000000,64,0};
        BOTH(MALI_GROUP_SUBMIT, si, waiting);
        wi = (struct mali_fence_wait_in){group.group,0,waiting.seqno,2000000};
        BOTH(MALI_FENCE_WAIT, wi, done);
        if (!done.signaled || result[0] != next || result[1] != (uint32_t)~next) {
            printf("FAIL deferred refresh iteration=%u GPU=%#x expected=%#x\n",i,result[0],next);
            return 13;
        }
    }
    printf("PASS 16 cross-batch GPU wait/signal, stable busy mirrors, idle catch-up; max_submit_us=%llu\n", max_us);
    printf("PASS autonomous idle/fence catch-up max_catchup_us=%llu\n", idle_max_us);
    IOConnectUnmapMemory64(conn, code.handle, mach_task_self(), mirror_addr);
    IOConnectUnmapMemory64(conn, data.handle, mach_task_self(), addr);
    IOServiceClose(conn);
    munmap(source, bytes);
    close(fd);
    puts("PASS file refresh: 32 child pwrite + VA reuse, 16 late mmap writes, 16 cross-batch wait-before-signal submits");
    return 0;
}
