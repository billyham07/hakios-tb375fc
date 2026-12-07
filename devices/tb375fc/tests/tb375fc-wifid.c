/* Clock bootstrap only: system wifid owns network selection and its keychain.
 * The old private credential file is deliberately not loaded or saved.
 */
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>

#define CLOCK "/private/var/db/tb375fc-utc"

static void note(const char *s)
{
    printf("tb375fc-wifid: %s\n", s); fflush(stdout);
    sysctlbyname("kern.tbwifi_note", NULL, NULL, (void *)s, strlen(s) + 1);
}
static int load(const char *path, void *data, size_t n)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    struct stat st;
    if (fd < 0) return -1;
    int ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == 0 && !(st.st_mode & 077) &&
        st.st_size == (off_t)n && read(fd, data, n) == (ssize_t)n;
    close(fd); return ok ? 0 : -1;
}
static int save(const char *path, const void *data, size_t n)
{
    char tmp[160]; snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    int ok = write(fd, data, n) == (ssize_t)n && fsync(fd) == 0;
    if (close(fd)) ok = 0;
    if (ok && rename(tmp, path) == 0) {
        int dir = open("/private/var/db", O_RDONLY); if (dir >= 0) { fsync(dir); close(dir); }
        return 0;
    }
    unlink(tmp); return -1;
}
/* NTP's originate timestamp must echo our random transmit cookie. */
static int sync_clock(void)
{
    struct addrinfo hint = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *list = NULL;
    if (getaddrinfo("pool.ntp.org", "123", &hint, &list)) return -1;
    int ok = -1;
    for (struct addrinfo *a = list; a && ok; a = a->ai_next) {
        int fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) continue;
        struct timeval timeout = { 2, 0 }; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        uint8_t query[48] = { 0x23 }, reply[48]; arc4random_buf(query + 40, 8);
        if (!connect(fd, a->ai_addr, a->ai_addrlen) && send(fd, query, sizeof(query), 0) == sizeof(query) &&
            recv(fd, reply, sizeof(reply), 0) == sizeof(reply) && (reply[0] & 7) == 4 &&
            (reply[0] >> 6) != 3 && reply[1] > 0 && reply[1] <= 15 && !memcmp(reply + 24, query + 40, 8)) {
            uint32_t sec; memcpy(&sec, reply + 40, 4);
            int64_t unix_sec = (int64_t)ntohl(sec) - 2208988800LL;
            if (unix_sec >= 1704067200LL && unix_sec < 2085978496LL) {
                struct timeval tv = { (time_t)unix_sec, 0 };
                if (!settimeofday(&tv, NULL)) {
                    int one = 1;
                    int r = sysctlbyname("kern.tbrtc_sync", NULL, NULL, &one, sizeof(one));
                    note(r == 0 ? "UTC synchronized over Wi-Fi (NTP) and written to MT6685 RTC"
                                : "UTC synchronized over Wi-Fi (NTP)");
                    ok = 0;
                }
            }
        }
        close(fd);
    }
    freeaddrinfo(list); return ok;
}
/* Seed a default device name ("iPad") in SystemConfiguration if unset, so configd
 * publishes Setup:/System and bluetoothd/Settings advertise "iPad" instead of "(null)".
 * Never overwrites an existing non-empty user-assigned ComputerName.
 */
static int ensure_device_name(void)
{
    void *sc = dlopen("/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration", RTLD_NOW);
    if (!sc) return -1;
    typedef const void *SCPreferencesRef;
    SCPreferencesRef (*p_create)(CFAllocatorRef, CFStringRef, CFStringRef) = dlsym(sc, "SCPreferencesCreate");
    CFDictionaryRef (*p_get)(SCPreferencesRef, CFStringRef) = dlsym(sc, "SCPreferencesPathGetValue");
    Boolean (*p_set_comp)(SCPreferencesRef, CFStringRef, CFStringEncoding) = dlsym(sc, "SCPreferencesSetComputerName");
    Boolean (*p_set_local)(SCPreferencesRef, CFStringRef) = dlsym(sc, "SCPreferencesSetLocalHostName");
    Boolean (*p_commit)(SCPreferencesRef) = dlsym(sc, "SCPreferencesCommitChanges");
    Boolean (*p_apply)(SCPreferencesRef) = dlsym(sc, "SCPreferencesApplyChanges");
    if (!p_create || !p_get || !p_set_comp || !p_set_local || !p_commit || !p_apply) return -1;
    SCPreferencesRef prefs = p_create(kCFAllocatorDefault, CFSTR("tb375fc-wifid"), NULL);
    if (!prefs) return -1;
    int need = 1;
    CFDictionaryRef sys = p_get(prefs, CFSTR("/System/System"));
    if (sys && CFGetTypeID(sys) == CFDictionaryGetTypeID()) {
        CFTypeRef cur = CFDictionaryGetValue(sys, CFSTR("ComputerName"));
        if (cur && CFGetTypeID(cur) == CFStringGetTypeID() && CFStringGetLength((CFStringRef)cur) > 0)
            need = 0;
    }
    int ok = 0;
    if (need) {
        Boolean s1 = p_set_comp(prefs, CFSTR("iPad"), kCFStringEncodingUTF8);
        Boolean s2 = p_set_local(prefs, CFSTR("iPad"));
        Boolean c = p_commit(prefs);
        Boolean a = p_apply(prefs);
        char msg[128];
        snprintf(msg, sizeof(msg), "seeded default device name iPad (set=%d/%d commit=%d apply=%d)", s1, s2, c, a);
        note(msg);
        ok = (s1 && c) ? 0 : -1;
    } else {
        /* Re-apply once at boot in case configd came up after preferences already existed. */
        (void)p_apply(prefs);
    }
    CFRelease(prefs);
    return ok;
}

int main(int argc, char **argv)
{
    if (argc == 2) {
        int action = !strcmp(argv[1], "off") ? 1 : !strcmp(argv[1], "on") ? 2 : !strcmp(argv[1], "reconnect") ? 3 : 0;
        if (!action) return 2;
        if (action == 1 || action == 2) {
            /* Tell wifid's persistent preference too; a bare driver POWER request is
             * immediately undone by wifid while its own preference still says on. */
            void *mw = dlopen("/System/Library/PrivateFrameworks/MobileWiFi.framework/MobileWiFi", RTLD_NOW);
            CFTypeRef (*create)(CFAllocatorRef, int) = mw ? dlsym(mw, "WiFiManagerClientCreate") : NULL;
            void (*power)(CFTypeRef, Boolean) = mw ? dlsym(mw, "WiFiManagerClientSetPower") : NULL;
            CFTypeRef manager = create ? create(kCFAllocatorDefault, 0) : NULL;
            if (!manager || !power) { note("MobileWiFi power API unavailable"); return 1; }
            power(manager, action == 2);
            CFRelease(manager);
        } else if (sysctlbyname("kern.tbwifi_control", NULL, NULL, &action, sizeof(action))) {
            perror("Wi-Fi control"); return 1;
        }
        note(action == 1 ? "system Wi-Fi off requested" : action == 2 ? "system Wi-Fi on requested" : "disconnect/reconnect requested");
        return 0;
    }
    umask(077);
    time_t floor = 0;
    if (!load(CLOCK, &floor, sizeof(floor)) && floor > time(NULL) && floor >= 1704067200LL) {
        struct timeval tv = { floor, 0 };
        if (!settimeofday(&tv, NULL)) note("UTC floor restored from Data");
    }
    int name_done = (ensure_device_name() == 0);
    note("clock service ready; networks managed by system wifid");
    unsigned tick = 0, next_sync = 0;
    for (;;) {
        if (!name_done && tick <= 12) name_done = (ensure_device_name() == 0);
        char status[128] = { 0 }; size_t n = sizeof(status);
        if (tick >= next_sync && !sysctlbyname("kern.tbwifi_status", status, &n, NULL, 0) && strstr(status, "phase=4"))
            next_sync = tick + (sync_clock() ? 6 : 720);
        if (!(tick % 12)) {
            time_t now = time(NULL);
            if (now >= 1704067200LL) save(CLOCK, &now, sizeof(now));
        }
        tick++; sleep(5);
    }
}
