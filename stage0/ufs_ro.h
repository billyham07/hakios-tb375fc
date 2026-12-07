/* Fixed-purpose, polled UFSHCI reader. No storage-write API exists. */
#ifndef TB375FC_UFS_RO_H
#define TB375FC_UFS_RO_H
#include <stdint.h>
#include <stddef.h>
#define UFS_RO_PROP "tb375fc,ufs-ro"
#define UFS_RO_LUN 2u
#define UFS_RO_BLOCK 4096u
#define UFS_RO_HEAD_LBA 8u
#define UFS_RO_TAIL_LBA 120u
#define UFS_RO_TAIL_BLOCKS 16u
#define UFS_RO_SNAPSHOT_WORDS 15u
#define UFS_RO_RESULT_BYTES (64u + 2u * UFS_RO_SNAPSHOT_WORDS * 4u + 64u)
enum { UFS_RO_OK, UFS_RO_ENTRY, UFS_RO_PRECHECK, UFS_RO_STOP,
       UFS_RO_SWITCH, UFS_RO_POLICY, UFS_RO_TIMEOUT, UFS_RO_RESPONSE,
       UFS_RO_RESTORE, UFS_RO_DMA_RANGE, UFS_RO_INIT, UFS_RO_INIT_BUSY,
       UFS_RO_WRITE_VERIFY };
struct ufs_ro_result {
    uint32_t status, restored, commands, completed, head_bytes, tail_bytes;
    uint32_t head_crc, tail_crc, ocs, response, stage;
    uint32_t before[UFS_RO_SNAPSHOT_WORDS], after[UFS_RO_SNAPSHOT_WORDS];
    uint8_t head[64];
    uint32_t failure_valid, failure_is, failure_dbr;
    uint32_t m1a_state, write_sent, write_completed, log_crc;
};
int ufs_init_permitted(const uint32_t *, const uint8_t *, uintptr_t);
int ufs_m1a_write_permitted(const uint32_t *, const uint8_t *, uintptr_t, uintptr_t);
#ifdef UFS_COLD_READ
struct ufs_cold_result {
    struct ufs_ro_result read;
    uint32_t restored, stage, sent, completed, polls, flag, ocs, response, is, dbr;
};
void ufs_cold_probe(uintptr_t, struct ufs_cold_result *);
void ufs_cold_init(struct ufs_cold_result *);
void ufs_cold_encode(const struct ufs_cold_result *, uint8_t *);
#endif
int ufs_ro_permitted(const uint32_t *utrd, const uint8_t *ucd,
                     uintptr_t ucd_addr, uintptr_t data_addr);
void ufs_ro_probe(uintptr_t mmio, struct ufs_ro_result *result);
void ufs_ro_encode(const struct ufs_ro_result *result, uint8_t *wire);
void stage0_ufs_main(uint8_t *fdt);
#endif
