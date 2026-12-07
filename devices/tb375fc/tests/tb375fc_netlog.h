/* Pre-include for the unchanged upstream userland/src/net_test.m.
 * Keep stdout, and mirror status lines to kern.tbwifi_note so devloop's live USB captures them.
 */
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <sys/sysctl.h>
static int tbnet_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
static int
tbnet_printf(const char *format, ...)
{
    char text[1024]; va_list args;
    va_start(args, format); int n = vsnprintf(text, sizeof(text), format, args); va_end(args);
    fputs(text, stdout); fflush(stdout);
    size_t len = strlen(text);
    for (size_t at = 0; at < len;) {
        char line[240]; size_t used = 0;
        while (at < len && text[at] != '\n' && used < sizeof(line) - 1) line[used++] = text[at++];
        if (at < len && text[at] == '\n') at++;
        line[used] = 0;
        if (used) (void)sysctlbyname("kern.tbwifi_note", NULL, NULL, line, used + 1);
    }
    return n;
}
#define printf tbnet_printf
