// SPDX-License-Identifier: MIT
// Adapted from Ken-u/MaliMetal ed4d549 NativeMaliMetalPlugin.mm:
// bootArgValue and timelineThread. Included after consoleLine.
#include <stdarg.h>
#include <sys/sysctl.h>
#include <time.h>

static bool bootArgValue(const char *name, char *out, size_t outSize) {
    if (!outSize) return false;
    char args[2048] = {};
    size_t size = sizeof(args) - 1;
    if (sysctlbyname("kern.bootargs", args, &size, nullptr, 0)) return false;
    const size_t length = strlen(name);
    for (const char *at = args; (at = strstr(at, name)); at += length) {
        if ((at != args && at[-1] != ' ') || at[length] != '=') continue;
        const char *value = at + length + 1;
        size_t n = strcspn(value, " ");
        if (n >= outSize) n = outSize - 1;
        memcpy(out, value, n);
        out[n] = 0;
        return true;
    }
    return false;
}
static void mlog(const char *fmt, ...) {
    char line[161];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    consoleLine(line);
}
static void *timelineThread(void *) {
    uint64_t cursor = 0;
    for (;;) {
        usleep(2000000);
        mlog("tl sync %llu", (unsigned long long)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000));
        // MALI_LOG keeps 160 bytes. Never split or truncate a timeline record:
        // the frontend advances the cursor only for complete records that fit.
        char text[150];
        while (native_bridge_metal_timeline(&cursor, text, sizeof(text)))
            mlog("tl %s", text);
    }
    return nullptr;
}
static void configureMetalTracing(void) {
    char value[32];
    if (bootArgValue("mali-ycbcr-filter", value, sizeof(value)))
        setenv("M2V_YCBCR_FILTER", value, 0);
    else
        setenv("M2V_YCBCR_FILTER", "device", 0);
    mlog("ycbcr-filter=%s", getenv("M2V_YCBCR_FILTER") ?: "device");
    // AdrenoMetal 9c09d41 / c135133 on metal2vulkan 555b13d5: metal-flow=<bits> (1 lowering thread, 2 submit at
    // commit, 4 warm pass; all by default) and pipelines compiled on the asking thread (PanVK, like Turnip,
    // compiles inside vkCreate*Pipelines). Purgeable discards need the frontend's resource holds, which the
    // Ken-u frontend does not make yet: NATIVE_METAL_PURGE=0 keeps Volatile resources placed.
    // Without the boot argument (the command line has little room left), the first line of /private/var/tb375fc-metal/metal-flow.
    if (bootArgValue("metal-flow", value, sizeof(value))) setenv("NATIVE_METAL_FLOW", value, 1);
    else if (FILE *f = fopen("/private/var/tb375fc-metal/metal-flow", "r")) {
        char line[16] = {};
        if (fgets(line, sizeof(line), f)) { line[strcspn(line, "\r\n ")] = 0; if (line[0]) setenv("NATIVE_METAL_FLOW", line, 1); }
        fclose(f);
        if (!line[0]) setenv("NATIVE_METAL_FLOW", "6", 1);
    } else {
        // TB375FC default 6: submit at commit and the warm pass, no lowering thread. Bit 1 (the lowering thread) cost about 3 fps of
        // 24 home gestures (7: 78.7-79.3 fps; 0: 81.0-81.7; 2: 81.9; 6: 82.1; m2v555-20261114/cfg1, cfg2). The 720ef1ce bridge
        // ignores the variable.
        setenv("NATIVE_METAL_FLOW", "6", 1);
    }
    setenv("METAL2VULKAN_COMPILE_ON_ASKING_THREAD", "1", 0);
    setenv("NATIVE_METAL_PURGE", "0", 0);
    mlog("metal-flow=%s", getenv("NATIVE_METAL_FLOW") ?: "?");
}
static void startMetalTimeline(void) {
    char value[8];
    if (bootArgValue("mali-timeline", value, sizeof(value)) && !strcmp(value, "1")) {
        pthread_t thread;
        if (!pthread_create(&thread, nullptr, timelineThread, nullptr))
            pthread_detach(thread);
    }
}
