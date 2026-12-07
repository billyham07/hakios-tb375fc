#ifndef TB375FC_UFS_LINK_H
#define TB375FC_UFS_LINK_H
#include <stdint.h>
#include <stddef.h>
#ifdef UFS_DEVICE_RESET
#define UFS_LINK_TRACES 17u
#define UFS_LINK_RESET_BYTES 20u
#else
#define UFS_LINK_TRACES 20u
#define UFS_LINK_RESET_BYTES 0u
#endif
#define UFS_LINK_DIAG_WORDS 14u
#define UFS_LINK_EXTRA_BYTES (24u+UFS_LINK_TRACES*12u+UFS_LINK_DIAG_WORDS*4u+UFS_LINK_RESET_BYTES)
enum { LINK_UIC_ERROR=9, LINK_UIC_TIMEOUT, LINK_NOT_READY,
       LINK_RESTORE_ERROR, LINK_HIBERN8_ERROR, LINK_POLICY_ERROR,
       LINK_RESET_RELEASE_ERROR, LINK_RESET_ASSERT_ERROR };
struct ufs_link_result {
    uint32_t count, hcs, changed, restored, verified, uecpa;
    uint32_t trace[UFS_LINK_TRACES][3], saved[3];
    uint32_t engine_lost, link_started;
    /* First failure only: flags, opcode/reason/status, then 12 raw HCI regs. */
    uint32_t failure[UFS_LINK_DIAG_WORDS];
#ifdef UFS_DEVICE_RESET
    uint32_t reset_flags;
    uint64_t reset_result[2];
#endif
};
void ufs_link_init(struct ufs_link_result *);
unsigned ufs_link_start(uintptr_t, struct ufs_link_result *);
unsigned ufs_link_quiesce(uintptr_t, struct ufs_link_result *);
void ufs_link_encode(const struct ufs_link_result *, uint8_t *);
void ufs_link_clear_events(uintptr_t);
#ifdef UFS_DEVICE_RESET
unsigned ufs_reset_release(struct ufs_link_result *);
unsigned ufs_reset_assert(struct ufs_link_result *);
#endif
#endif
