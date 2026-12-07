/* Fixed TB375FC read-only extension; DMA addresses are never CPU pointers. */
#ifndef TB375FC_DISPLAY_READPROBE_H
#define TB375FC_DISPLAY_READPROBE_H
#include "display_snapshot.h"
#define DISPLAY_READPROBE_MAX_READS 244u
#define DISPLAY_READPROBE_LOG_BOUND (DISPLAY_READPROBE_MAX_READS * 22u + 4096u)
#define DISPLAY_READPROBE_WAIT_LIMIT 1000000u
int display_readprobe_profile_valid(const uint8_t *fdt, uint32_t available);
int display_readprobe_mmio_allowed(uintptr_t address);
int display_readprobe_larb_clock_on(uint32_t gates);
int display_readprobe_capacity(unsigned cap);
void display_readprobe_fingerprint_reset(void);
void display_readprobe_observe(uintptr_t address, uint32_t value);
int display_readprobe_fingerprint_valid(void);
void display_readprobe_set_fdt(const uint8_t *fdt);
unsigned display_readprobe_log(uint8_t *log, unsigned cap);
#endif
