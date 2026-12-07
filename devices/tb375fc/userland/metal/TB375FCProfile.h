// SPDX-License-Identifier: MIT
// TB375FC: a sampling profiler of the render server's Metal threads, in the process itself, while
// /private/var/tb375fc-metal/profile exists as the device opens (no boot argument: the command line has no room).
// Every millisecond it stops each watched thread (thread_suspend), reads its pc, lr and frame-pointer chain, and lets it go;
// every 30 s it writes, per thread kind, the samples' top program counters (self) and the top return addresses anywhere in the
// chain (inclusive), each as image+offset, to the kernel's log ("P| ..."). Offsets symbolize offline against the bundle
// (llvm-symbolizer --obj=HakiosMetal 0xOFFSET) or libvulkan_panfrost.dylib.
#pragma once
#include <mach/mach.h>
#include <mach/thread_act.h>
#include <pthread.h>
#include <dlfcn.h>
#include <stdarg.h>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace tb375fc_profile {
static const char *const kKinds[] = {"native-metal-encode", "com.apple.coreanimation.display.primary", "metal2vulkan-lowering",
                                     "metal2vulkan-queue-wait-0", "com.apple.coreanimation.render-server"};
static constexpr unsigned kKindCount = sizeof(kKinds) / sizeof(kKinds[0]);
static constexpr unsigned kDepth = 24;
struct Watched { thread_act_t port; unsigned kind; uintptr_t stackLow, stackHigh; };
struct Counts { std::unordered_map<uintptr_t, uint32_t> self, inclusive; uint64_t samples = 0, idle = 0; };

static void findThreads(std::vector<Watched> &out) {
    for (Watched &w : out) mach_port_deallocate(mach_task_self(), w.port);
    out.clear();
    thread_act_array_t threads = nullptr; mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) return;
    const thread_act_t self = mach_thread_self();
    for (mach_msg_type_number_t i = 0; i < count; i++) {
        bool kept = false;
        pthread_t p = threads[i] == self ? nullptr : pthread_from_mach_thread_np(threads[i]);
        if (p) {
            char name[64] = {};
            pthread_getname_np(p, name, sizeof(name));
            for (unsigned k = 0; k < kKindCount && !kept; k++) {
                if (strcmp(name, kKinds[k])) continue;
                const uintptr_t high = (uintptr_t)pthread_get_stackaddr_np(p);
                out.push_back({threads[i], k, high - pthread_get_stacksize_np(p), high});
                kept = true;
            }
        }
        if (!kept) mach_port_deallocate(mach_task_self(), threads[i]);
    }
    mach_port_deallocate(mach_task_self(), self);
    vm_deallocate(mach_task_self(), (vm_address_t)threads, count * sizeof(thread_act_t));
}

static void sampleOne(const Watched &w, Counts &c) {
    if (thread_suspend(w.port) != KERN_SUCCESS) return;
    arm_thread_state64_t state = {};
    mach_msg_type_number_t n = ARM_THREAD_STATE64_COUNT;
    uintptr_t chain[kDepth]; unsigned depth = 0;
    const bool got = thread_get_state(w.port, ARM_THREAD_STATE64, (thread_state_t)&state, &n) == KERN_SUCCESS;
    if (got) {
        chain[depth++] = (uintptr_t)arm_thread_state64_get_pc(state);
        chain[depth++] = (uintptr_t)arm_thread_state64_get_lr(state);
        uintptr_t fp = (uintptr_t)arm_thread_state64_get_fp(state);
        while (depth < kDepth && fp >= w.stackLow && fp + 16 <= w.stackHigh && !(fp & 7)) {
            const uintptr_t *frame = (const uintptr_t *)fp;
            const uintptr_t next = frame[0], ret = frame[1];
            if (!ret) break;
            chain[depth++] = ret;
            if (next <= fp) break;
            fp = next;
        }
    }
    thread_resume(w.port);
    if (!got) return;
    // A thread blocked in the kernel (a wait) is idle: its pc is a mach trap's return in libsystem_kernel.
    c.samples++;
    Dl_info info = {};
    static std::unordered_map<uintptr_t, bool> kernelPc;
    auto it = kernelPc.find(chain[0]);
    bool idle;
    if (it != kernelPc.end()) idle = it->second;
    else {
        idle = dladdr((void *)chain[0], &info) && info.dli_fname && strstr(info.dli_fname, "libsystem_kernel");
        kernelPc[chain[0]] = idle;
    }
    if (idle) { c.idle++; }
    c.self[chain[0]]++;
    std::unordered_set<uintptr_t> seen;
    for (unsigned i = 0; i < depth; i++) if (seen.insert(chain[i]).second) c.inclusive[chain[i]]++;
}

static void consoleRow(void (*log)(const char *), const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void consoleRow(void (*log)(const char *), const char *fmt, ...) {
    char line[160]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof(line), fmt, ap); va_end(ap); log(line);
}

static void describe(uintptr_t pc, char *out, size_t size) {
    Dl_info info = {};
    if (!dladdr((void *)pc, &info) || !info.dli_fbase) { snprintf(out, size, "?%lx", (unsigned long)pc); return; }
    const char *image = info.dli_fname ? strrchr(info.dli_fname, '/') : nullptr;
    image = image ? image + 1 : (info.dli_fname ?: "?");
    const unsigned long offset = (unsigned long)(pc - (uintptr_t)info.dli_fbase);
    // our images have no exported names for their insides: the offset alone; system images: the nearest exported name too
    const bool own = strstr(image, "HakiosMetal") || strstr(image, "libvulkan_panfrost");
    if (!own && info.dli_sname) snprintf(out, size, "%.24s+%lx %.40s", image, offset, info.dli_sname);
    else snprintf(out, size, "%.24s+%lx", image, offset);
}

static void dump(void (*log)(const char *), Counts *counts, unsigned window) {
    for (unsigned k = 0; k < kKindCount; k++) {
        Counts &c = counts[k];
        if (!c.samples) continue;
        consoleRow(log, "P| w%u %s samples=%llu idle=%llu", window, kKinds[k], (unsigned long long)c.samples, (unsigned long long)c.idle);
        for (int which = 0; which < 2; which++) {
            auto &map = which ? c.inclusive : c.self;
            std::vector<std::pair<uint32_t, uintptr_t>> top;
            for (auto &e : map) top.push_back({e.second, e.first});
            std::sort(top.begin(), top.end(), [](auto &a, auto &b) { return a.first > b.first; });
            const size_t n = std::min<size_t>(top.size(), which ? 45 : 30);
            for (size_t i = 0; i < n; i++) {
                char where[96]; describe(top[i].second, where, sizeof(where));
                consoleRow(log, "P| w%u k%u %s %5.1f%% %s", window, k, which ? "inc" : "self", 100.0 * top[i].first / c.samples, where);
            }
        }
        c = Counts();
    }
}

static void *sampler(void *arg) {
    void (*log)(const char *) = (void (*)(const char *))arg;
    pthread_setname_np("tb375fc-profile");
    std::vector<Watched> watched;
    Counts counts[kKindCount];
    unsigned ticks = 0, window = 0;
    for (;;) {
        if (ticks % 1000 == 0) findThreads(watched);
        for (const Watched &w : watched) sampleOne(w, counts[w.kind]);
        usleep(1000);
        if (++ticks % 30000 == 0) dump(log, counts, ++window);
    }
    return nullptr;
}

static void start(void (*log)(const char *)) {
    if (access("/private/var/tb375fc-metal/profile", F_OK) != 0) return;
    pthread_t thread;
    if (!pthread_create(&thread, nullptr, sampler, (void *)log)) { pthread_detach(thread); log("profile: sampling on"); }
}
}  // namespace tb375fc_profile
