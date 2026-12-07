/* Real backboardd bridge replay, following HakiOS userland/src/rwtouch.c.
 * Compile with -I<variant>/userland/src; sign with ldid -S. Run over SSH:
 *   multitouch-replay contacts 2       (or 10)
 *   multitouch-replay pinch 0.08 0.30 800
 * Coordinates are normalized logical display coordinates, not raw panel pixels.
 */
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <sys/sysctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include "hakios.input.h"

static int fd = -1;
static unsigned down;
static double last_x[10], last_y[10];
static int post(unsigned finger, unsigned type, double x, double y) {
    struct hakios_touch t = {.type = type, .finger = finger,
        .x = (uint32_t)(x * 65535 + 0.5), .y = (uint32_t)(y * 65535 + 0.5)};
    if (write(fd, &t, sizeof(t)) != (ssize_t)sizeof(t)) return -1;
    last_x[finger] = x; last_y[finger] = y;
    if (type == HAKIOS_TOUCH_UP) down &= ~(1u << finger);
    else down |= 1u << finger;
    return 0;
}
static void release(void) {
    for (unsigned i = 0; i < 10; i++) if (down & (1u << i))
        post(i, HAKIOS_TOUCH_UP, last_x[i], last_y[i]);
}
static void interrupted(int sig) { release(); _exit(128 + sig); }
static unsigned status(void) {
    char line[512]; size_t size = sizeof(line);
    if (sysctlbyname("kern.tbtouch_status", line, &size, NULL, 0)) { perror("touch status"); exit(1); }
    puts(line);
    char *p = strstr(line, "tests=");
    return p ? (unsigned)strtoul(p + 6, NULL, 10) : 0;
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "status")) { status(); return 0; }
    if (argc == 3 && !strcmp(argv[1], "irq")) {
        int n = atoi(argv[2]), value = 1;
        if (n < 1 || n > 100) return 2;
        unsigned before = status();
        for (int i = 0; i < n; i++) {
            if (sysctlbyname("kern.tbtouch_irq_test", NULL, NULL, &value, sizeof(value))) { perror("EINT test"); return 1; }
            usleep(100000);
        }
        unsigned after = status();
        printf("EINT software interrupt: delivered=%u requested=%d\n", after - before, n);
        return after - before != (unsigned)n;
    }
    int pinch = argc == 5 && !strcmp(argv[1], "pinch");
    int contacts = argc == 3 && !strcmp(argv[1], "contacts");
    unsigned count = contacts ? (unsigned)atoi(argv[2]) : 2;
    double r0 = pinch ? strtod(argv[2], NULL) : 0.12;
    double r1 = pinch ? strtod(argv[3], NULL) : 0.20;
    int ms = pinch ? atoi(argv[4]) : 700;
    if ((!pinch && !contacts) || count < 1 || count > 10 || !isfinite(r0) || !isfinite(r1) ||
        r0 < 0.02 || r0 > 0.4 || r1 < 0.02 || r1 > 0.4 || ms < 100 || ms > 10000) {
        fprintf(stderr, "usage: %s status | irq 1..100 | contacts 1..10 | pinch R0 R1 MS (radii 0.02..0.4)\n", argv[0]);
        return 2;
    }
    fd = open("/dev/hakios-touch", O_WRONLY);
    if (fd < 0) { perror("open /dev/hakios-touch"); return 1; }
    atexit(release); signal(SIGINT, interrupted); signal(SIGTERM, interrupted);
    for (int step = 0; step <= ms / 8; step++) {
        double r = r0 + (r1 - r0) * step / (ms / 8);
        for (unsigned i = 0; i < count; i++) {
            double angle = count == 2 ? i * M_PI : i * 2 * M_PI / count;
            if (post(i, step ? HAKIOS_TOUCH_MOVE : HAKIOS_TOUCH_DOWN,
                0.5 + r * cos(angle), 0.55 + r * sin(angle))) {
                perror("touch write"); return 1;
            }
        }
        usleep(8000);
    }
    usleep(100000); release(); close(fd); fd = -1;
    printf("multitouch-replay: contacts=%u radius=%.2f->%.2f duration=%dms released\n", count, r0, r1, ms);
    return 0;
}
