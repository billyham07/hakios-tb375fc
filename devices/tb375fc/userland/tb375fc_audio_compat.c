/* iPad7,3 20F66 VirtualAudio's alternate VAD unconditionally asks the iPhone-only
 * ActuatorSettingsFactory for settings, even when no Actuator device is exposed.
 * J207 falls into its Invalid Product Type throw and aborts all audio initialization.
 * Use the factory's existing empty/default settings case on this iPad (this module
 * UUID, one instruction). The empty system route itself was a stale MobileGestalt cache (docs/audio.md).
 * Evidence: work/evidence/audio-20261116/virtualaudio-xrefs.txt and media logs.
 */
#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <libkern/OSCacheControl.h>
#include <sys/sysctl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int audio_patched;
static void audio_note(const char *line)
{
    fprintf(stderr, "%s\n", line);
    sysctlbyname("kern.tbwifi_note", NULL, NULL, (void *)line, strlen(line) + 1);
}

static void audio_image(const struct mach_header *header, intptr_t slide)
{
    (void)slide;
    if (audio_patched || header->magic != MH_MAGIC_64) return;
    static const unsigned char uuid[16] = {0x2c,0xf6,0x5a,0xbd,0x9b,0x1d,0x35,0x23,
        0xba,0x79,0x8c,0xf6,0x73,0x76,0xfc,0x60};
    const struct load_command *lc = (const void *)((const struct mach_header_64 *)header + 1);
    int match = 0;
    for (unsigned i = 0; i < header->ncmds; i++) {
        if (lc->cmd == LC_UUID && !memcmp(((const struct uuid_command *)lc)->uuid, uuid, 16)) match = 1;
        lc = (const void *)((const char *)lc + lc->cmdsize);
    }
    if (!match) return;
    audio_patched = 1;
    volatile uint32_t *insn = (void *)((uintptr_t)header + 0x2fdbbc);
    if (*insn != 0x7102a81f) { audio_note("tb375fc-audio-compat: VirtualAudio instruction mismatch"); return; }
    vm_address_t page = (vm_address_t)insn & ~((vm_address_t)vm_page_size - 1);
    kern_return_t kr = vm_protect(mach_task_self(), page, vm_page_size, FALSE,
        VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
    if (kr) {
        char line[128]; snprintf(line, sizeof(line), "tb375fc-audio-compat: VirtualAudio writable error=%d", kr);
        audio_note(line); return;
    }
    *insn = 0x14000009; /* b +0x24 -> existing empty/default settings at 0x2fdbe0 */
    sys_icache_invalidate((void *)insn, sizeof(*insn));
    kr = vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    char line[160]; snprintf(line, sizeof(line), "tb375fc-audio-compat: J207 VirtualAudio empty actuator settings installed RX=%d", kr);
    audio_note(line);
}

__attribute__((constructor)) static void audio_init(void)
{
    if (strcmp(getprogname(), "mediaserverd")) return;
    char model[64] = ""; size_t size = sizeof(model);
    if (sysctlbyname("hw.machine", model, &size, NULL, 0) || strcmp(model, "iPad7,3")) return;
    _dyld_register_func_for_add_image(audio_image);
}
