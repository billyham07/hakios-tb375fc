// SPDX-License-Identifier: MIT
// Included by the 720ef1ce/Ken frontend, after gCountsSurfaceUse is defined.
#include "mali_uapi.h"

namespace {
struct TBCommandTracker {
    unsigned connection = 0;
    using Call = int (*)(unsigned, unsigned, const void *, size_t, void *, size_t *);
    Call call = nullptr;
    TBCommandTracker() {
        if (!gCountsSurfaceUse) return;
        void *h = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);
        if (!h) return;
        auto match = (void *(*)(const char *))dlsym(h, "IOServiceMatching");
        auto service = (unsigned (*)(unsigned, void *))dlsym(h, "IOServiceGetMatchingService");
        auto open = (int (*)(unsigned, unsigned, unsigned, unsigned *))dlsym(h, "IOServiceOpen");
        auto release = (int (*)(unsigned))dlsym(h, "IOObjectRelease");
        call = (Call)dlsym(h, "IOConnectCallStructMethod");
        if (!match || !service || !open || !release || !call) return;
        unsigned port = service(0, match(MALI_SERVICE));
        if (port) { open(port, mach_task_self(), 0, &connection); release(port); }
        mali_cb_track query = {};
        if (!invoke(query) || query.version != 1) {
            auto close = (int (*)(unsigned))dlsym(h, "IOServiceClose");
            if (connection && close) close(connection);
            connection = 0;
        }
        NBLOG(@"native-metal: command-buffer display fence %@", connection ? @"v1" : @"unavailable");
    }
    bool invoke(mali_cb_track &state) {
        if (!connection || !call) return false;
        mali_cb_track result = {};
        size_t size = sizeof result;
        if (call(connection, MALI_CB_TRACK, &state, sizeof state, &result, &size) || size != sizeof result) return false;
        state = result;
        return true;
    }
};
static TBCommandTracker &tbCommandTracker() { static TBCommandTracker tracker; return tracker; }
static uint64_t tbCommandBegin() {
    if (!gCountsSurfaceUse) return 0;
    mali_cb_track state = {}; state.op = MALI_CB_BEGIN;
    return tbCommandTracker().invoke(state) ? state.ticket : 0;
}
static void tbCommandEnd(uint64_t ticket) {
    if (!ticket) return;
    mali_cb_track state = {}; state.op = MALI_CB_END; state.ticket = ticket;
    if (!tbCommandTracker().invoke(state)) NBLOG(@"native-metal: command-buffer fence end failed %llu", ticket);
}
static bool tbCommandEarlyWait() {
    // Both A/B paths register every CB, including offscreen/compute/blit work.
    // Only CA's wait returns early; actual scheduled/completed callbacks stay real.
    static const bool on = [] {
        bool enabled = access("/private/var/tb375fc-metal/cb-early-wait", F_OK) == 0;
        NBLOG(@"native-metal: command-buffer early scheduled wait %@", enabled ? @"enabled" : @"disabled");
        return enabled;
    }();
    return on;
}
}
