/* Native BackBoardServices brightness -> dual-SGM kernel control.
 * The 20F66 BKS ABI is float GetCurrent(void), read from the native display state.
 * Unlike replacing BLControl's ALS wait, this keeps backboardd's HID startup intact.
 * Only brightness is bridged; display power is owned by IOMFB selector 12.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <sys/sysctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include <errno.h>

static void note(const char *s)
{
    puts(s); fflush(stdout);
    sysctlbyname("kern.tbwifi_note", NULL, NULL, (void *)s, strlen(s) + 1);
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "status")) {
        const char *keys[] = {"mode", "ready", "level", "power", "applied", "applied_power",
            "code0", "code1", "enable0", "enable1", "error", "restored"};
        for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
            char key[64]; int value; size_t n = sizeof(value);
            snprintf(key, sizeof(key), "kern.tbbl_%s", keys[i]);
            if (!sysctlbyname(key, &value, &n, NULL, 0)) printf("%s=%d\n", key, value);
            else printf("%s: %s\n", key, strerror(errno));
        }
        return 0;
    }
    if (argc == 3 && (!strcmp(argv[1], "mode") || !strcmp(argv[1], "level"))) {
        char key[64], *end; long v = strtol(argv[2], &end, 10);
        if (*end || v < 0 || v > (!strcmp(argv[1], "mode") ? 2 : 4095)) return 2;
        int value = (int)v; snprintf(key, sizeof(key), "kern.tbbl_%s", argv[1]);
        if (sysctlbyname(key, NULL, NULL, &value, sizeof(value))) { perror(key); return 1; }
        return 0;
    }
    void *h = dlopen("/System/Library/PrivateFrameworks/BackBoardServices.framework/BackBoardServices", RTLD_NOW);
    float (*get)(void) = h ? dlsym(h, "BKSDisplayBrightnessGetCurrent") : NULL;
    if (!get) { fprintf(stderr, "BKS brightness unavailable: %s\n", dlerror()); return 1; }
    if (argc == 2 && !strcmp(argv[1], "get")) {
        printf("brightness=%.6f\n", get()); return 0;
    }
    if (argc != 2 || strcmp(argv[1], "bridge")) {
        fprintf(stderr, "usage: tb375fc-display get | bridge | status | mode 0..2 | level 0..4095\n"); return 2;
    }
    int last = -1;
    note("tb375fc-display: native BKS brightness bridge started");
    for (;;) {
        float value = get();
        if (isfinite(value) && value >= 0 && value <= 1) {
            /* Slider zero is minimum visible brightness, not screen-off. */
            int level = 16 + (int)(value * (4095 - 16) + 0.5f);
            if (level != last && !sysctlbyname("kern.tbbl_level", NULL, NULL, &level, sizeof(level))) {
                if (last < 0 || abs(level - last) >= 32) {
                    char line[128]; snprintf(line, sizeof(line), "tb375fc-display: native=%.4f level=%d", value, level); note(line);
                }
                last = level;
            }
        }
        usleep(100000);
    }
}
