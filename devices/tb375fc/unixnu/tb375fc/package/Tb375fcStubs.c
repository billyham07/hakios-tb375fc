/*
 * TB375FC: definitions for the weak hooks the sheng iPadOS 27 bring-up patches reference
 * (zzzz-sheng-ipados27-bringup.patch, source-storage-runtime.patch). Sheng links its own BootLog
 * and source-storage archives; TB375FC has neither yet, so the hooks do nothing.
 *   boot_log_rounds: only polled with boot-arg sheng-log=1, which this board never sets.
 *   native_source_storage_start: no source storage on this board yet.
 */
#include <stdint.h>

volatile uint32_t boot_log_rounds;

void native_source_storage_start(void);
void
native_source_storage_start(void)
{
}
