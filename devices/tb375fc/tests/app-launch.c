/* Host-scriptable stock application launch, following HakiOS battery_test.c's SBS URL path.
 * Runs inside Darwin: real SpringBoardServices requests, not coordinate guessing or simulated apps.
 * app-launch app com.apple.mobiletimer
 * app-launch url prefs:root=BATTERY_USAGE
 * app-launch status MobileTimer   (process presence only, not a UI-health assertion)
 * app-launch fbreport now        (kern.hakios.tb_fb_kinds: the layer kinds the framebuffer drew)
 * app-launch shot 5               (kern.tbshot_now=5: one screenshot into the mrdump ring, tagged 5)
 * app-launch mark /private/var/tb-mark  (what /private/var is, the marker's lines so far, then one line more)
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/mount.h>
#include <sys/time.h>
#include <fcntl.h>
#include <unistd.h>
#include <ifaddrs.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <net/if.h>
#include <poll.h>
#include <sys/socket.h>
#include <stdarg.h>

static void
net_report(const char *format, ...)
{
    char line[256]; va_list args;
    va_start(args, format); vsnprintf(line, sizeof(line), format, args); va_end(args);
    fputs(line, stdout); fflush(stdout);
    size_t len = strlen(line); if (len && line[len - 1] == '\n') line[--len] = 0;
    (void)sysctlbyname("kern.tbwifi_note", NULL, NULL, line, len + 1);
}

static int
net(const char *host)
{
    struct ifaddrs *ifs = NULL;
    int have_ip = 0;
    if (!getifaddrs(&ifs)) {
        for (struct ifaddrs *p = ifs; p; p = p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
            char ip[INET_ADDRSTRLEN];
            struct sockaddr_in *sin = (struct sockaddr_in *)p->ifa_addr;
            if (inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip))) {
                net_report("app-launch: net interface=%s IPv4=%s flags=0x%x\n", p->ifa_name, ip, p->ifa_flags);
                if (!strcmp(p->ifa_name, "en0") && sin->sin_addr.s_addr && !(p->ifa_flags & IFF_LOOPBACK)) have_ip = 1;
            }
        }
        freeifaddrs(ifs);
    }
    void *sc = dlopen("/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration", RTLD_NOW);
    if (sc) {
        CFTypeRef (*create)(CFAllocatorRef, CFStringRef, void *, void *) = dlsym(sc, "SCDynamicStoreCreate");
        CFPropertyListRef (*copy)(CFTypeRef, CFStringRef) = dlsym(sc, "SCDynamicStoreCopyValue");
        CFTypeRef store = create ? create(NULL, CFSTR("tb375fc-net"), NULL, NULL) : NULL;
        CFPropertyListRef state = store && copy ? copy(store, CFSTR("State:/Network/Global/IPv4")) : NULL;
        if (state && CFGetTypeID(state) == CFDictionaryGetTypeID()) {
            CFStringRef router = CFDictionaryGetValue((CFDictionaryRef)state, CFSTR("Router"));
            char ip[INET_ADDRSTRLEN];
            if (router && CFGetTypeID(router) == CFStringGetTypeID() &&
                CFStringGetCString(router, ip, sizeof(ip), kCFStringEncodingUTF8)) {
                net_report("app-launch: net gateway=%s\n", ip);
                struct sockaddr_in gateway = { 0 };
                gateway.sin_len = sizeof(gateway); gateway.sin_family = AF_INET;
                if (inet_pton(AF_INET, ip, &gateway.sin_addr) == 1) {
                    int ping = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
                    if (ping >= 0) {
                        uint8_t packet[16] = { 8, 0, 0, 0, 0x37, 0x5f, 0, 1 };
                        uint32_t sum = 0;
                        for (unsigned i = 0; i < sizeof(packet); i += 2) sum += packet[i] << 8 | packet[i + 1];
                        while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
                        packet[2] = (uint8_t)(~sum >> 8); packet[3] = (uint8_t)~sum;
                        struct pollfd wait = { ping, POLLIN, 0 };
                        ssize_t sent = sendto(ping, packet, sizeof(packet), 0, (struct sockaddr *)&gateway, sizeof(gateway));
                        uint8_t reply[128]; ssize_t n = -1;
                        if (sent == sizeof(packet) && poll(&wait, 1, 2000) > 0) n = recv(ping, reply, sizeof(reply), 0);
                        unsigned at = n > 0 && (reply[0] >> 4) == 4 ? (reply[0] & 15) * 4 : 0;
                        net_report("app-launch: net gateway-ping=%s\n", n >= (ssize_t)(at + 8) && reply[at] == 0 ? "reply" : "no-reply");
                        close(ping);
                    }
                }
            }
        }
        if (state) CFRelease(state);
        if (store) CFRelease(store);
        dlclose(sc);
    }
    fflush(stdout);
    if (!have_ip) { net_report("app-launch: net no en0 IPv4 lease\n"); return 1; }
    struct addrinfo hint = { 0 }, *res = NULL;
    hint.ai_family = AF_INET; hint.ai_socktype = SOCK_STREAM;
    int error = getaddrinfo(host, "80", &hint, &res);
    if (error) { net_report("app-launch: net DNS %s: %s\n", host, gai_strerror(error)); return 1; }
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &((struct sockaddr_in *)res->ai_addr)->sin_addr, ip, sizeof(ip));
    net_report("app-launch: net DNS %s=%s\n", host, ip);
    int fd = socket(AF_INET, SOCK_STREAM, 0), ok = 0;
    if (fd >= 0) {
        int flags = fcntl(fd, F_GETFL, 0); fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int connected = connect(fd, res->ai_addr, (socklen_t)res->ai_addrlen);
        struct pollfd wait = { fd, POLLOUT, 0 };
        if (connected == 0 || (errno == EINPROGRESS && poll(&wait, 1, 5000) > 0)) {
            int so_error = 0; socklen_t slen = sizeof(so_error);
            if (!getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &slen) && !so_error) {
                fcntl(fd, F_SETFL, flags);
                struct timeval timeout = { 5, 0 };
                setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
                char request[512], reply[512];
                int len = snprintf(request, sizeof(request), "GET / HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", host);
                if (len > 0 && len < (int)sizeof(request) && send(fd, request, len, 0) == len) {
                    ssize_t n = recv(fd, reply, sizeof(reply) - 1, 0);
                    if (n > 0) {
                        reply[n] = 0; char *end = strpbrk(reply, "\r\n"); if (end) *end = 0;
                        net_report("app-launch: net HTTP %s: %s\n", host, reply); ok = !strncmp(reply, "HTTP/", 5);
                    }
                }
            } else net_report("app-launch: net TCP error=%d\n", so_error);
        } else net_report("app-launch: net TCP %s\n", strerror(errno));
        close(fd);
    }
    freeaddrinfo(res); fflush(stdout);
    return ok ? 0 : 1;
}

/* Persistent /private/var check: print the filesystem under PATH's directory, PATH's lines so far,
 * then append "boot N boottime=S" (N = lines before + 1) and fsync. */
static int
mark(const char *path)
{
    struct statfs fs;
    if (statfs("/private/var", &fs) == 0)
        printf("app-launch: mark var fstype=%s from=%s blocks=%llu free=%llu bsize=%u\n", fs.f_fstypename,
            fs.f_mntfromname, (unsigned long long)fs.f_blocks, (unsigned long long)fs.f_bfree, (unsigned)fs.f_bsize);
    else printf("app-launch: mark statfs %s\n", strerror(errno));
    static char text[4096];
    int lines = 0, fd = open(path, O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, text, sizeof(text) - 1);
        close(fd);
        if (n < 0) n = 0;
        text[n] = 0;
        for (char *p = text; *p; p++) if (*p == '\n') lines++;
        printf("app-launch: mark found %d line(s):\n%s", lines, text);
    } else printf("app-launch: mark none (%s)\n", strerror(errno));
    struct timeval bt; size_t len = sizeof(bt);
    if (sysctlbyname("kern.boottime", &bt, &len, NULL, 0)) bt.tv_sec = 0;
    char line[128];
    int m = snprintf(line, sizeof(line), "boot %d boottime=%ld\n", lines + 1, (long)bt.tv_sec);
    fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    int ok = fd >= 0 && write(fd, line, (size_t)m) == m && fsync(fd) == 0 && fcntl(fd, F_FULLFSYNC) == 0;
    if (fd >= 0) close(fd);
    printf("app-launch: mark wrote %s%s", ok ? "" : "FAILED ", line);
    fflush(stdout);
    return ok ? 0 : 1;
}

static int
status(const char *name)
{
    int mib[] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    size_t size = 0;
    if (sysctl(mib, 4, NULL, &size, NULL, 0)) goto error;
    size += 32 * sizeof(struct kinfo_proc);
    struct kinfo_proc *processes = malloc(size);
    if (!processes) goto error;
    if (sysctl(mib, 4, processes, &size, NULL, 0)) {
        free(processes);
        goto error;
    }
    int count = 0;
    for (size_t i = 0; i < size / sizeof(*processes); i++) {
        if (strcmp(processes[i].kp_proc.p_comm, name)) continue;
        printf("app-launch: status %s pid=%d state=%d\n", name,
               processes[i].kp_proc.p_pid, processes[i].kp_proc.p_stat);
        count++;
    }
    free(processes);
    if (!count) printf("app-launch: status %s not-running\n", name);
    return count ? 0 : 1;
error:
    fprintf(stderr, "app-launch: process query: %s\n", strerror(errno));
    return 1;
}

int
main(int argc, char **argv)
{
    if (argc != 3 || (strcmp(argv[1], "app") && strcmp(argv[1], "url") && strcmp(argv[1], "status") &&
                      strcmp(argv[1], "shot") && strcmp(argv[1], "fbreport") && strcmp(argv[1], "mark") && strcmp(argv[1], "net"))) {
        fprintf(stderr, "usage: app-launch {app BUNDLE_ID | url URL | status PROCESS_NAME | shot TAG | fbreport now | mark PATH | net HOST}\n");
        return 2;
    }
    if (!strcmp(argv[1], "net")) return net(argv[2]);
    if (!strcmp(argv[1], "status")) return status(argv[2]);
    if (!strcmp(argv[1], "mark")) return mark(argv[2]);
    if (!strcmp(argv[1], "fbreport")) {
        static char text[2048];
        size_t len = sizeof(text) - 1;
        int r = sysctlbyname("kern.hakios.tb_fb_kinds", text, &len, NULL, 0);
        if (r) printf("app-launch: fbreport %s\n", strerror(errno));
        else printf("app-launch: fbreport\n%s", text);
        fflush(stdout);
        return r ? 1 : 0;
    }
    if (!strcmp(argv[1], "shot")) {
        int tag = atoi(argv[2]);
        int r = sysctlbyname("kern.tbshot_now", NULL, NULL, &tag, sizeof(tag));
        printf("app-launch: shot %d %s\n", tag, r ? strerror(errno) : "ok");
        fflush(stdout);
        return r ? 1 : 0;
    }
    void *sbs = dlopen("/System/Library/PrivateFrameworks/SpringBoardServices.framework/SpringBoardServices", RTLD_NOW);
    if (!sbs) {
        fprintf(stderr, "app-launch: SpringBoardServices: %s\n", dlerror());
        return 1;
    }
    int result = -1;
    if (!strcmp(argv[1], "app")) {
        int (*launch)(CFStringRef, Boolean) = (int (*)(CFStringRef, Boolean))dlsym(sbs, "SBSLaunchApplicationWithIdentifier");
        CFStringRef identifier = CFStringCreateWithCString(NULL, argv[2], kCFStringEncodingUTF8);
        if (!launch || !identifier) {
            fprintf(stderr, "app-launch: application launch API or identifier unavailable\n");
        } else {
            result = launch(identifier, false);
        }
        if (identifier) CFRelease(identifier);
    } else {
        int (*open_url)(CFURLRef, Boolean) = (int (*)(CFURLRef, Boolean))dlsym(sbs, "SBSOpenSensitiveURLAndUnlock");
        CFURLRef url = CFURLCreateWithBytes(NULL, (const UInt8 *)argv[2], strlen(argv[2]), kCFStringEncodingUTF8, NULL);
        if (!open_url || !url) {
            fprintf(stderr, "app-launch: URL launch API or URL unavailable\n");
        } else {
            result = open_url(url, true);
        }
        if (url) CFRelease(url);
    }
    printf("app-launch: %s %s result=%d\n", argv[1], argv[2], result);
    fflush(stdout);
    dlclose(sbs);
    return result ? 1 : 0;
}
