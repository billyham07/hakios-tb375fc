// SPDX-License-Identifier: MIT
// TB375FC iPadOS 16.5 platform entry for Ken-u/MaliMetal's NativeMetal frontend.
// Dynamic _MTLDevice registration follows Scion's HakiosMetalVK.mm (MIT).
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>
#import <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "frontend/NativeBridgeMetalFrontend.h"
#include "bridge/NativeMetalObjects.h"
#include "mali_uapi.h"
#include "TB375FCProfile.h"

static bool gStderrRedirected;
static void consoleLine(const char *line) {
    if (!gStderrRedirected) fprintf(stderr, "TB375FCMaliMetal: %s\n", line);
    // Sandboxed backboardd cannot open a console; use the driver's log selector.
    static unsigned connection;
    static bool tried;
    typedef void *(*Match)(const char *);
    typedef unsigned (*Service)(unsigned, void *);
    typedef int (*Open)(unsigned, unsigned, unsigned, unsigned *);
    typedef int (*Call)(unsigned, unsigned, const void *, size_t, void *, size_t *);
    static Call call;
    if (!tried) {
        tried = true;
        void *h = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);
        if (h) {
            auto match = (Match)dlsym(h, "IOServiceMatching");
            auto service = (Service)dlsym(h, "IOServiceGetMatchingService");
            auto open = (Open)dlsym(h, "IOServiceOpen");
            call = (Call)dlsym(h, "IOConnectCallStructMethod");
            if (match && service && open) {
                unsigned port = service(0, match(MALI_SERVICE));
                if (port) open(port, mach_task_self(), 0, &connection);
            }
        }
    }
    if (connection && call) {
        mali_log_in in = {};
        snprintf(in.text, sizeof(in.text), "metal16 %s: %.160s", getprogname(), line);
        call(connection, MALI_LOG, &in, sizeof(in), nullptr, nullptr);
    }
}
static int consoleWrite(void *, const char *bytes, int length) {
    for (int at = 0; at < length; at += 150) {
        char line[160] = {};
        int count = length - at; if (count > 150) count = 150;
        memcpy(line, bytes + at, count); consoleLine(line);
    }
    return length;
}
#include "TB375FCMetalTrace.h"

static void fault(int sig, siginfo_t *info, void *context) {
    ucontext_t *uc = (ucontext_t *)context;
    char line[256];
    snprintf(line, sizeof(line), "fault sig=%d addr=%p pc=%#llx lr=%#llx x0=%#llx x1=%#llx", sig, info->si_addr,
        uc->uc_mcontext->__ss.__pc, uc->uc_mcontext->__ss.__lr, uc->uc_mcontext->__ss.__x[0], uc->uc_mcontext->__ss.__x[1]);
    consoleLine(line);
    uintptr_t fp = uc->uc_mcontext->__ss.__fp;
    for (unsigned i = 0; fp && !(fp & 7) && i < 16; ++i) {
        uint64_t pair[2]; vm_size_t got = 0;
        if (vm_read_overwrite(mach_task_self(), fp, sizeof(pair), (vm_address_t)pair, &got) || got != sizeof(pair)) break;
        snprintf(line, sizeof(line), "fault frame %u lr=%#llx", i, pair[1]); consoleLine(line);
        if (pair[0] <= fp) break; fp = pair[0];
    }
    signal(sig, SIG_DFL); raise(sig);
}
static void installMetalFailureLog(void) {
    typedef void (^FailureBlock)(NSUInteger, const char *, NSUInteger, NSString *);
    typedef void (*SetBlock)(FailureBlock);
    typedef void (*Report)(NSUInteger, const char *, NSUInteger, NSString *, ...);
    auto set = (SetBlock)dlsym(RTLD_DEFAULT, "MTLSetReportFailureBlock");
    auto get = (FailureBlock (*)(void))dlsym(RTLD_DEFAULT, "MTLGetReportFailureBlock");
    auto report = (Report)dlsym(RTLD_DEFAULT, "MTLReportFailure");
    if (!set || !get || !report) return;
    FailureBlock previous = get();
    static FailureBlock hook;
    hook = ^(NSUInteger type, const char *function, NSUInteger line, NSString *message) {
        char text[192]; snprintf(text, sizeof(text), "Metal failure type=%lu at %s:%lu", (unsigned long)type, function ?: "?", (unsigned long)line); consoleLine(text);
        const char *reason = message.UTF8String ?: "no reason";
        consoleWrite(nullptr, reason, (int)strlen(reason));
        // Forward to the original policy rather than suppressing its assertion.
        set(previous); report(type, function, line, @"%@", message); set(hook);
    };
    set(hook);
}
extern "C" void tb375fc_metal_ca_install(id device, void (*log)(const char *));
// The frontend's telemetry table (threads' CPU, waits and their callers, frame attribution, the last command buffers), one
// "T| row" line each with the status lines, while /private/var/tb375fc-metal/telemetry exists as the process starts (no boot argument:
// the command line has no room).
extern "C" size_t native_bridge_metal_telemetry(char *out, size_t size);
static void telemetryLines(void) {
    static const bool on = access("/private/var/tb375fc-metal/telemetry", F_OK) == 0;
    if (!on) return;
    static char table[8192];
    native_bridge_metal_telemetry(table, sizeof(table));
    for (char *row = table; *row;) {
        char *end = strchr(row, '\n');
        if (end) *end = 0;
        char line[160]; snprintf(line, sizeof(line), "T| %s", row); consoleLine(line);
        if (!end) break;
        row = end + 1;
    }
    // Every 60 s, the runtime's non-zero work counts about holding, waiting, checks and submission ("W| name value"), where the
    // frontend exports native_bridge_metal_work_counts_text (the m2v555 one; the 720ef1ce one has none).
    static unsigned ticks;
    if (++ticks % 6) return;
    static auto counts = (size_t (*)(char *, size_t))dlsym(RTLD_DEFAULT, "native_bridge_metal_work_counts_text");
    if (!counts) return;
    static char text[65536];
    counts(text, sizeof(text));
    static const char *keys[] = {"check", "held", "hold", "wait", "gate", "step", "group", "park", "sleep", "schedul", "submi",
                                 "batch", "pass", "turn", "behind", "settle", "lower", "inbox", "wake"};
    for (char *row = text; *row;) {
        char *end = strchr(row, '\n');
        if (end) *end = 0;
        bool keep = !strchr(row, '"') && !strchr(row, '{') && strncmp(row, "file ", 5) && strncmp(row, "line ", 5);
        bool match = false;
        for (const char *key : keys) if (strstr(row, key)) { match = true; break; }
        if (keep && match) { char line[160]; snprintf(line, sizeof(line), "W| %s", row); consoleLine(line); }
        if (!end) break;
        row = end + 1;
    }
}
static void *statusThread(void *) {
    for (;;) {
        sleep(10);
        telemetryLines();
        char text[512] = {};
        native_bridge_metal_status(text, sizeof(text));
        consoleLine(text);
        uint64_t work[10] = {};
        if (native_bridge_metal_work_stats(work)) {
            snprintf(text, sizeof(text), "vkpipe n=%llu failed=%llu total_us=%llu max_us=%llu wait_us=%llu",
                work[0], work[4], work[1], work[2], work[3]);
            consoleLine(text);
        }
        NmbShaderCacheStats cache = {};
        if (native_bridge_metal_shader_cache_stats(&cache)) {
            snprintf(text, sizeof(text), "cache hit=%llu miss=%llu write=%llu rejected=%llu read_fail=%llu write_fail=%llu",
                cache.hits, cache.misses, cache.writes, cache.rejected, cache.read_failures, cache.write_failures);
            consoleLine(text);
            snprintf(text, sizeof(text), "drivercache load=%llu hit=%llu miss=%llu save=%llu unchanged=%llu truncated=%llu mismatched=%llu",
                cache.driver_loads, cache.driver_hits, cache.driver_misses, cache.driver_saves, cache.driver_unchanged,
                cache.driver_truncated, cache.driver_mismatched);
            consoleLine(text);
        }
    }
    return nullptr;
}
static void uncaught(NSException *exception) {
    consoleLine(exception.description.UTF8String ?: "uncaught Objective-C exception");
    for (NSNumber *address in exception.callStackReturnAddresses) {
        char line[80]; snprintf(line, sizeof(line), "exception frame %#llx", address.unsignedLongLongValue); consoleLine(line);
    }
}
static void missing(const char *klass, const char *selector) {
    char line[192]; snprintf(line, sizeof(line), "missing %s %s", klass, selector); consoleLine(line);
}
extern "C" id tb375fc_metal_device(void) {
    static id device;
    static bool tried;
    @synchronized([NSProcessInfo class]) {
        if (tried) return device;
        tried = true;
        char driver[1024] = {}, cache[1024] = {};
        const char *icd = getenv("TB375FC_VK_ICD");
        if (icd) strlcpy(driver, icd, sizeof(driver));
        else {
            Dl_info info = {};
            dladdr((void *)&tb375fc_metal_device, &info);
            strlcpy(driver, info.dli_fname ?: "", sizeof(driver));
            char *slash = strrchr(driver, '/');
            if (!slash) { consoleLine("cannot locate bundle"); return nil; }
            strlcpy(slash + 1, "libvulkan_panfrost.dylib", sizeof(driver) - (slash + 1 - driver));
        }
        // Ken-u/MaliMetal: launchd's dirs_cleaner empties mobile/tmp at boot,
        // including this system's confstr cache directory. Prefer the user's
        // persistent Library/Caches, not a different temporary directory.
        const passwd *user = getpwuid(getuid());
        if (user && user->pw_dir && user->pw_dir[0]) {
            snprintf(cache, sizeof(cache), "%s/Library/Caches/com.apple.%s", user->pw_dir, getprogname());
            mkdir(cache, 0700);
            strlcat(cache, "/tb375fc-metal", sizeof(cache));
            mkdir(cache, 0700);
        }
        if (!cache[0] || access(cache, W_OK) != 0) {
            consoleLine("persistent shader cache unavailable; using confstr fallback");
            if (!confstr(_CS_DARWIN_USER_CACHE_DIR, cache, sizeof(cache) - 32))
                strlcpy(cache, "/private/var/tmp/", sizeof(cache));
            strlcat(cache, "tb375fc-metal", sizeof(cache));
            mkdir(cache, 0700);
        }
        consoleLine(cache);
        setenv("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 1);
        setenv("METAL2VULKAN_SHADER_CACHE_OPTIONAL", "1", 0);
        setenv("NMB_LOG_STDERR", "1", 0);
        setenv("METAL2VULKAN_LOG_PIPELINES", "1", 0);
        configureMetalTracing();
        CFPreferencesSetAppValue(CFSTR("CAEnableIOSurfaceCompression"), kCFBooleanFalse, kCFPreferencesCurrentApplication);
        CFPreferencesSetAppValue(CFSTR("CAEnableFramebufferCompression"), kCFBooleanFalse, kCFPreferencesCurrentApplication);
        CFPreferencesSetAppValue(CFSTR("CAEnableDeepFramebuffer"), kCFBooleanFalse, kCFPreferencesCurrentApplication);
        setenv("CA_DISABLE_FRAMEBUFFER_COMPRESSION", "1", 1);
        if (!strcmp(getprogname(), "backboardd")) {
            // Keep compositor Metal command encoding at QuartzCore priority (54, above SpringBoard 46)
            // so AMP 4P+4E scheduling does not push native-metal-encode onto E-cores during swipes.
            setenv("NATIVE_METAL_ENCODE_PRIORITY", "54", 0);
        }
        native_bridge_metal_set_console(consoleLine);
        NSSetUncaughtExceptionHandler(uncaught);
        device = native_bridge_metal_open(driver, cache, 0, missing);
        if (device) {
            tb375fc_metal_ca_install(device, consoleLine);
            if (!strcmp(getprogname(), "backboardd")) {
                startMetalTimeline();
                pthread_t thread;
                if (!pthread_create(&thread, nullptr, statusThread, nullptr)) pthread_detach(thread);
                tb375fc_profile::start(consoleLine);
            }
        }
        char line[256]; snprintf(line, sizeof(line), "device=%s ICD=%s", device ? [[device name] UTF8String] : "nil", driver);
        consoleLine(line);
        return device;
    }
}
static bool allowListMatches(const char *name) {
    FILE *f = fopen("/private/var/tb375fc-metal/allow.txt", "r");
    if (!f) return false;
    char line[128];
    bool matched = false;
    while (fgets(line, sizeof(line), f)) {
        size_t n = strcspn(line, "\r\n");
        line[n] = 0;
        if (!line[0] || line[0] == '#') continue;
        if (!strcmp(line, "*") || !strcmp(line, name)) { matched = true; break; }
    }
    fclose(f);
    return matched;
}
@interface TB375FCMetalEntry : NSObject
- (id)deviceForAcceleratorPort:(unsigned)port NS_RETURNS_RETAINED;
@end
@implementation TB375FCMetalEntry
- (id)deviceForAcceleratorPort:(unsigned)port {
    (void)port;
    // iOS 16 clients with Apple-only pipeline libraries keep their existing renderer;
    // WebKit.GPU (ANGLE WebGL + CoreAnimation), Maps (VectorKit) and explicit tests use MaliMetal.
    const char *name = getprogname();
    bool ok = !strcmp(name, "backboardd") || !strcmp(name, "metal-smoke") || !strcmp(name, "angle-test") ||
              !strcmp(name, "Maps") || !strcmp(name, "MobileNotes") || !strcmp(name, "MobileSlideShow") ||
              !strcmp(name, "Freeform") || !strcmp(name, "Weather") ||
              !strcmp(name, "ci-test") || !strcmp(name, "ci-test2") ||
              !strcmp(name, "ci-filter-test") || !strcmp(name, "ycbcr-metal-test") ||
              !strcmp(name, "scenekit-metal-test") || !strcmp(name, "spritekit-metal-test") ||
              (!strcmp(name, "com.apple.WebKit.GPU") && access("/private/var/tb375fc-metal/no-webkit-metal", F_OK) != 0) ||
              (getenv("TB375FC_METAL_ALLOW") != nullptr) || allowListMatches(name);
    if (!ok) return nil;
    return tb375fc_metal_device();
}
@end
__attribute__((constructor)) static void registerDevice(void) {
    Class base = objc_getClass("_MTLDevice");
    if (!base || objc_getClass("HakiosMetalDevice")) return;
    Class cls = objc_allocateClassPair(base, "HakiosMetalDevice", 0);
    if (!cls) return;
    Method init = class_getInstanceMethod([TB375FCMetalEntry class], @selector(deviceForAcceleratorPort:));
    class_addMethod(cls, @selector(initWithAcceleratorPort:), method_getImplementation(init), method_getTypeEncoding(init));
    class_addProtocol(cls, @protocol(MTLDevice));
    if (Protocol *spi = objc_getProtocol("MTLDeviceSPI")) class_addProtocol(cls, spi);
    objc_registerClassPair(cls);
    consoleLine("registered HakiosMetalDevice for iOS 16.5");
    if (!strcmp(getprogname(), "backboardd")) {
        FILE *stream = funopen(nullptr, nullptr, consoleWrite, nullptr, nullptr);
        if (stream) { gStderrRedirected = true; stderr = stream; setvbuf(stream, nullptr, _IONBF, 0); }
        installMetalFailureLog();
        struct sigaction action = {}; action.sa_sigaction = fault; action.sa_flags = SA_SIGINFO | SA_RESETHAND;
        sigemptyset(&action.sa_mask);
        sigaction(SIGABRT, &action, nullptr); sigaction(SIGSEGV, &action, nullptr); sigaction(SIGBUS, &action, nullptr);
    }
}
