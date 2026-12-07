/* TB375FC-only passive OVL configuration snapshot. No display write API. */
#ifndef TB375FC_DISPLAY_SNAPSHOT_H
#define TB375FC_DISPLAY_SNAPSHOT_H
#include <stdint.h>
#include <stddef.h>
#define DISPLAY_LOG_CAP 12288u
int display_profile_valid(const uint8_t *fdt, uint32_t available);
int display_mmio_allowed(uintptr_t address);
int display_power_on(uint32_t control);
int display_clock_on(uint32_t gates, unsigned engine);
void display_snapshot_set_fdt(const uint8_t *fdt);
unsigned display_snapshot_log(uint8_t *log, unsigned cap);
#endif
