/*
 * TB375FC MT6897 Video Coprocessor (VCP) + Hardware Video Decoder (VDEC) driver.
 *
 * References:
 *   - work/references/buntos-TB375FC (origin/main):
 *       0013/0104 (HWV IMGPLL, vdecsys/vdecsys-soc gates, CLK_TOP_MMUP/VDEC)
 *       0053/0054 (HWV VDE0/VDE1 domains, SPM MM_PROC_DORMANT)
 *       0211/0213/0216 (MT6897 disp_iommu/mdp_iommu shared 34-bit L1 table, hyp-mmu type 2, ATF sec banks)
 *       0217/0218-soc-mediatek-add-the-MT6897-video-coprocessor.patch
 *       0220-soc-mediatek-mtk-dvfsrc-add-MT6897.patch (DVFSRC_INIT keep_boot_level)
 *       0221/0222-media-mediatek-add-the-MT6897-video-decoder.patch (H.264/HEVC/VP9/AV1)
 *
 * Strictly on-demand (zero boot impact; powered down on session close and on orderly LOS return).
 * Exposes:
 *   - /dev/hakios-vdec character device (multi-frame H.264/HEVC/VP9/AV1 hardware decode up to 4K)
 *   - sysctl kern.tbvcp_probe:
 *       1 = boot VCP, verify VCP_READY + logger IPI, cleanly park & stop
 *       2 = boot VCP and keep running
 *       3 = full built-in 160x128 SMPTE H.264 HW decode -> MM21->NV12 -> bit-exact CRC32 verify
 *       0 = stop VCP if running
 */

#ifndef TB375FC_VCP_H
#define TB375FC_VCP_H

#include "tb375fc_vdec_sample.h"

#define TBVCP_SRAM_PHYS         0x1ea00000u
#define TBVCP_SRAM_SIZE         0x40000u
#define TBVCP_CFG_PHYS          0x1ec24000u
#define TBVCP_CORE0_PHYS        0x1ec30000u
#define TBVCP_MBOX0_PHYS        0x1ecfb000u
#define TBVCP_MBOX_COUNT        5u

#define TBVCP_TOPCK_PHYS        0x10000000u
#define TBVCP_HWV_PHYS          0x10320000u
#define TBVCP_LARB5_PHYS        0x1600d000u /* VDEC LAT -> disp_iommu */
#define TBVCP_VDECSOC_PHYS      0x1600f000u
#define TBVCP_LARB4_PHYS        0x1602e000u /* VDEC CORE -> mdp_iommu */
#define TBVCP_VDECSYS_PHYS      0x1602f000u
#define TBVCP_DIOMMU_PHYS       0x1e802000u /* disp_iommu (sec_id=0) */

#define TBVCP_CLK_CFG_UPD1      0x0008u
#define TBVCP_CLK_CFG_UPD2      0x000cu
#define TBVCP_CLK_CFG_13        0x00e0u /* vdec: bits[3:0], pdn bit 7, upd1 bit 21 */
#define TBVCP_CLK_CFG_20        0x0150u /* mmup: bits[10:8], gate bit 15, upd2 bit 19 */
#define TBVCP_MMUP_UPD_BIT      (1u << 19)
#define TBVCP_VDEC_MUX_UPD      (1u << 21)
#define TBVCP_VDEC_MUX_PDN      (1u << 7)
#define TBVCP_VDEC_MUX_MASK     0xfu
#define TBVCP_VDEC_MUX_MP_D5_D2 4u

/* Hardware Voter (0x10320000, size 0x2000) */
#define TBVCP_HWV_CG23_SET      0x00b8u
#define TBVCP_HWV_CG23_DONE     0x1c5cu
#define TBVCP_HWV_PLL_SET       0x0190u
#define TBVCP_HWV_PLL_CLR       0x0194u
#define TBVCP_HWV_PLL_DONE      0x140cu
#define TBVCP_HWV_PLL_SET_STA   0x1464u
#define TBVCP_HWV_PLL_CLR_STA   0x1468u
#define TBVCP_HWV_PD_SET        0x0198u
#define TBVCP_HWV_PD_CLR        0x019cu
#define TBVCP_HWV_PD_EN         0x1410u
#define TBVCP_HWV_PD_DONE       0x141cu
#define TBVCP_HWV_PD_SET_STA    0x146cu
#define TBVCP_HWV_PD_CLR_STA    0x1470u

#define TBVCP_SMC_CONTROL       0xC200052CULL
#define TBVCP_OP_RESET_SET      2u
#define TBVCP_OP_RESET_RELEASE  3u
#define TBVCP_SMC_DAPC          0xC200052EULL

#define TBVCP_TO_SPM            0x94u
#define TBVCP_GIPC_IN_SET       0x98u
#define TBVCP_GIPC_HALT         (1u << 13)

#define TBVCP_CORE_WDT_IRQ      0x30u
#define TBVCP_CORE_SHM_ADDR     0x44u
#define TBVCP_CORE_SHM_SIZE     0x48u
#define TBVCP_CORE_REBOOT_H0    0x54u
#define TBVCP_CORE_REBOOT_H1    0x58u
#define TBVCP_READY_TO_REBOOT   0x34u
#define TBVCP_CORE_STATUS       0x70u
#define TBVCP_STATUS_STOPPED    0x7u
#define TBVCP_CORE_MON_PC       0x80u

#define TBVCP_MBOX_WORDS        64u
#define TBVCP_MBOX_SET          0x100u
#define TBVCP_MBOX_CLR          0x10cu

/* 3-tier IOVA layout (shared disp_iommu + mdp_iommu 34-bit L1 table, clear of camera 0x04000000):
 *   0x140000000 + 5 MiB   : VCP fixed SHM (VSI, logger, properties, MMDVFS)
 *   0x142000000 + 16 MiB  : Tier 1a slab (2x2MiB bitstream + small <=256KiB SW work bufs)
 *   0x08000000  + 16 MiB  : Tier 1a slab HW alias (small <=256KiB HW work bufs)
 *   0x143000000..0x150000000 : Tier 1b dynamic large SW work bufs (up to 208 MiB, freed on close)
 *   0x09000000..0x10000000   : Tier 1b dynamic large HW/UBE work bufs (up to 112 MiB, freed on close)
 *   0x10000000 + i*16MiB  : Tier 2 per-FB buffers (16 slots x up to 16 MiB = supports 4K!) */
#define TBVCP_SHM_IOVA_BASE     0x140000000ULL
#define TBVCP_SHM_SIZE          (4u * 1024u * 1024u)
#define TBVDEC_SW_IOVA_BASE     0x142000000ULL
#define TBVDEC_HW_IOVA_BASE     0x08000000ULL
#define TBVDEC_POOL_SIZE        (16u * 1024u * 1024u)
#define TBVDEC_DYN_SW_BASE      0x143000000ULL
#define TBVDEC_DYN_SW_LIMIT     0x14a000000ULL /* 0x14a..0x150 reserved for VENC SW */
#define TBVDEC_DYN_HW_BASE      0x09000000ULL
#define TBVDEC_DYN_HW_LIMIT     0x10000000ULL
#define TBVDEC_MAX_DYN_WORK     32u
#define TBVDEC_FB_IOVA_BASE     0x10000000ULL
#define TBVDEC_FB_IOVA_STRIDE   (16u * 1024u * 1024u)
#define TBVDEC_MAX_FBS          16u
#define TBVDEC_BS_SLOTS         2u
#define TBVDEC_BS_SLOT_SIZE     (4u * 1024u * 1024u) /* up to 4 MiB per AU (covers 2.5K/4K high-bitrate IDR) */

/* Sub-block offsets inside the 4 MiB VCP shared memory window */
#define TBVCP_OFF_VDEC          0x000000u /* 0x78000 */
#define TBVCP_SZ_VDEC           0x078000u
#define TBVCP_OFF_LOGGER        0x08a000u /* 0x180000 */
#define TBVCP_OFF_VDEC_PROP     0x210000u /* 0x400 */
#define TBVCP_OFF_VDEC_LOG      0x212000u /* 0x400 */
#define TBVCP_OFF_MMDVFS        0x320000u /* 0x1000 */

#define TBVCP_LOG_MAGIC         0x504c5402u
#define TBVCP_LOG_INFO_OFF      24u
#define TBVCP_LOG_BUF_OFF       32u
#define TBVCP_LOG_BUF_SIZE      (1024u * 1024u)
#define TBVCP_LOG_IPI_INIT      0x4c4f4701u
#define TBVCP_LOG_IPI_ENABLE    0x4c4f4702u
#define TBVCP_LOG_ON            0x101u

/* VDEC IPI protocol (buntOS 0222 mt6897-vdec-fw.h) */
#define TBVDEC_SRV_COMMON       1u
#define TBVDEC_SRV_RESOURCE     2u
#define TBVDEC_AP_INIT          0xa000u
#define TBVDEC_AP_START         0xa001u
#define TBVDEC_AP_DEINIT        0xa002u
#define TBVDEC_AP_RESET         0xa003u
#define TBVDEC_AP_SET_PARAM     0xa004u
#define TBVDEC_AP_FRAME_BUFFER  0xa006u
#define TBVDEC_VCU_INIT_DONE    0xb000u
#define TBVDEC_VCU_START_DONE   0xb001u
#define TBVDEC_VCU_DEINIT_DONE  0xb002u
#define TBVDEC_VCU_RESET_DONE   0xb003u
#define TBVDEC_VCU_PARAM_DONE   0xb004u
#define TBVDEC_VCU_FB_DONE      0xb006u
#define TBVDEC_VCU_PUT_FB       0xc000u
#define TBVDEC_VCU_LOCK_CORE    0xc001u
#define TBVDEC_VCU_UNLOCK_LAT   0xc004u
#define TBVDEC_VCU_MEM_ALLOC    0xc005u
#define TBVDEC_VCU_MEM_FREE     0xc006u
#define TBVDEC_VCU_CHECK_CODEC  0xc009u
#define TBVDEC_AP_CHECK_DONE    0xd008u

#define TBVDEC_MEM_SW           0u
#define TBVDEC_MEM_HW           1u
#define TBVDEC_MEM_UBE_HW       2u
#define TBVDEC_MEM_SHM          6u
#define TBVDEC_SET_DEC_PARAMS   22u
#define TBVDEC_SET_MMDVFS       23u
#define TBVDEC_MMDVFS_START     0u
#define TBVDEC_MMDVFS_END       4u

#define TBVDEC_CODEC_H264       1u
#define TBVDEC_CODEC_HEVC       2u
#define TBVDEC_CODEC_VP9        5u
#define TBVDEC_CODEC_AV1        12u
#define TBVDEC_FOURCC_H264      0x34363248u /* 'H264' */
#define TBVDEC_FOURCC_HEVC      0x43564548u /* 'HEVC' */
#define TBVDEC_FOURCC_VP9       0x30395056u /* 'VP90' */
#define TBVDEC_FOURCC_AV1       0x31305641u /* 'AV01' */
#define TBVDEC_FOURCC_MM21      0x31324d4du /* 'MM21' */

#define TBVDEC_INST_TAG         0x6275746f73000001ULL
#define TBVDEC_BS_TAG           0x6275746f62730000ULL
#define TBVDEC_FB_TAG           0x6275746f66620000ULL
#define TBVDEC_WORK_TAG         0x6275746f73770000ULL

#define TBVDEC_MMDVFS_INIT      0u
#define TBVDEC_MMDVFS_CLKMUX    1u
#define TBVDEC_MMDVFS_MAX_OPP   8u
#define TBVDEC_MMDVFS_MUX_VDEC  0u
#define TBVDEC_MMDVFS_SYNC_FUNC 0x0cu
#define TBVDEC_MMDVFS_SYNC_DATA 0x10u
#define TBVDEC_MMDVFS_MUX_EN    0x90u

#define TBVDEC_FB_ST_FW         0x1u
#define TBVDEC_FB_ST_SHOWN      0x2u

/* /dev/hakios-vdec userspace ioctl ABI */
struct tbvdec_open_req {
    uint32_t codec_id;
    uint32_t flags;
};

struct tbvdec_decode_req {
    uint64_t bs_ptr;
    uint32_t bs_len;
    uint32_t flags;      /* bit0 = drain after decode */
    uint64_t timestamp;
    uint32_t pic_w, pic_h, buf_w, buf_h, fourcc, dpb_sz;
    uint32_t disp_ready;
    uint32_t status;
};

struct tbvdec_frame_req {
    uint64_t dst_y;      /* userspace NV12 Y plane (0 = skip copyout, still detile+CRC32) */
    uint64_t dst_uv;     /* userspace NV12 UV plane */
    uint32_t y_cap;
    uint32_t uv_cap;
    uint64_t timestamp;
    uint32_t pic_w, pic_h, buf_w, buf_h;
    uint32_t y_crc32, uv_crc32;
    uint32_t frame_type;
    uint32_t remaining;
};

#define TBVDEC_IOC_OPEN         _IOW('V', 1, struct tbvdec_open_req)
#define TBVDEC_IOC_DECODE       _IOWR('V', 2, struct tbvdec_decode_req)
#define TBVDEC_IOC_DRAIN        _IOR('V', 3, uint32_t)
#define TBVDEC_IOC_FRAME        _IOWR('V', 4, struct tbvdec_frame_req)
#define TBVDEC_IOC_CLOSE        _IO('V', 5)

enum {
    TBVCP_IPI_OUT_VDEC_1        = 0,
    TBVCP_IPI_IN_VDEC_1         = 1,
    TBVCP_IPI_C_SLEEP_0         = 2,
    TBVCP_IPI_OUT_TEST_0        = 3,
    TBVCP_IPI_IN_ERROR_INFO_0   = 4,
    TBVCP_IPI_IN_READY_0        = 5,
    TBVCP_IPI_IN_RAM_DUMP_0     = 6,
    TBVCP_IPI_OUT_MMDVFS        = 9,
    TBVCP_IPI_IN_MMDVFS         = 10,
    TBVCP_IPI_OUT_MMQOS         = 11,
    TBVCP_IPI_IN_MMQOS          = 12,
    TBVCP_IPI_OUT_MMDEBUG       = 13,
    TBVCP_IPI_IN_MMDEBUG        = 14,
    TBVCP_IPI_HWVOTER_DEBUG     = 15,
    TBVCP_IPI_OUT_VENC_0        = 16,
    TBVCP_IPI_IN_VENC_0         = 17,
    TBVCP_IPI_OUT_MPOOL_0       = 18,
    TBVCP_IPI_IN_MPOOL_0        = 19,
    TBVCP_IPI_C_SLEEP_1         = 20,
    TBVCP_IPI_OUT_TEST_1        = 21,
    TBVCP_IPI_OUT_LOGGER_CTRL   = 22,
    TBVCP_IPI_OUT_VCPCTL_1      = 23,
    TBVCP_IPI_IN_ERROR_INFO_1   = 24,
    TBVCP_IPI_IN_LOGGER_CTRL    = 25,
    TBVCP_IPI_IN_READY_1        = 26,
    TBVCP_IPI_IN_RAM_DUMP_1     = 27,
    TBVCP_IPI_OUT_MPOOL_1       = 28,
    TBVCP_IPI_IN_MPOOL_1        = 29,
    TBVCP_IPI_COUNT             = 30
};

struct tbvcp_pin_desc { uint8_t ipi, mbox, words; };
struct tbvcp_slot { uint8_t mbox, pin, words, valid; };

struct tbvdec_share_obj { uint32_t id, len; uint8_t share_buf[64]; };
struct tbvdec_msg_prefix { uint32_t msg_id, ctx_id; int32_t status; uint32_t reserved; uint64_t ap_inst_addr; };
struct tbvdec_init_ack { struct tbvdec_msg_prefix p; uint64_t vcu_inst_addr; };
struct tbvdec_ack { struct tbvdec_msg_prefix p; int32_t codec_id; uint32_t no_need_put; uint64_t payload; };
struct tbvdec_mem_obj { uint32_t type, len; uint64_t iova, pa, va; };
struct tbvdec_mem_op { struct tbvdec_msg_prefix p; struct tbvdec_mem_obj mem; uint32_t vcp_addr[2]; };
struct tbvdec_ap_cmd { uint32_t msg_id, ctx_id; uint64_t vcu_inst_addr; uint32_t drain_type, reserved; };
struct tbvdec_ap_start { uint32_t msg_id, ctx_id; uint64_t vcu_inst_addr; uint32_t data[6]; };
struct tbvdec_ap_set_param { uint32_t msg_id, ctx_id; uint64_t vcu_inst_addr; uint32_t id, reserved; uint32_t data[10]; };
struct tbvdec_ipi_fb { uint64_t vdec_fb_va, y_fb_dma, c_fb_dma, dma_general_addr; int32_t general_size; uint32_t reserved; };
struct tbvdec_mmdvfs_ipi { uint8_t func, idx, opp, ack; uint32_t base; };

/* Exact VSI layout (buntOS 0222 mt6897-vdec-fw.h) */
struct tbvdec_fb_entry { uint64_t vdec_fb_va, timestamp; uint16_t field, frame_type; uint32_t reserved; };
struct tbvdec_ring_bs { uint64_t vdec_bs_va_list[64]; uint32_t read_idx, write_idx, count, reserved; };
struct tbvdec_ring_fb { struct tbvdec_fb_entry fb_list[64]; uint32_t read_idx, write_idx, count, reserved; };
struct tbvdec_dec_params {
    uint32_t dec_param_change, decode_mode, frame_size_width, frame_size_height;
    uint32_t fixed_max_frame_size_width, fixed_max_frame_size_height, fixed_max_frame_buffer_mode;
    uint64_t crc_path, golden_path;
    uint32_t wait_key_frame, nal_size_length, svp_mode, operating_rate;
    uint32_t decode_error_handle_mode, queued_frame_buf_count;
    int32_t priority, slice_count;
    uint32_t vpeek;
};
struct tbvdec_dec_info {
    uint32_t dpb_sz, vdec_changed_info;
    uint64_t bs_dma, bs_fd, fb_dma[8], fb_fd[8];
    uint64_t vdec_bs_va, vdec_fb_va;
    uint32_t fb_num_planes, index, error_map;
    uint64_t timestamp;
    uint32_t queued_frame_buf_count;
};
struct tbvdec_pic_info {
    uint32_t pic_w, pic_h, buf_w, buf_h;
    uint32_t fb_sz[8];
    uint32_t bitdepth, layout_mode, fourcc, field;
};
struct tbvdec_vsi {
    struct tbvdec_ring_bs list_free_bs;
    struct tbvdec_ring_fb list_free;
    struct tbvdec_ring_fb list_disp;
    struct tbvdec_dec_params dec_params;
    struct tbvdec_dec_info dec;
    struct tbvdec_pic_info pic;
    uint32_t color_desc[18];
    int32_t crop_left, crop_top;
    uint32_t crop_w, crop_h;
    uint32_t tpf_num, tpf_den;
    uint32_t video_formats[128][4];
    uint32_t vdec_framesizes[128][10];
    uint32_t aspect_ratio, fix_buffers, fix_buffers_svp, interlacing, codec_type;
    uint8_t input_driven, output_async, low_pw_mode, in_group, cpu_hint;
    int8_t crc_path[256], golden_path[256];
    uint64_t general_buf_dma;
    int32_t general_buf_fd;
    uint32_t general_buf_size;
    uint64_t meta_buf_dma;
    int32_t meta_buf_fd;
    uint32_t meta_buf_size;
    uint32_t ipi_blocked, interlacing_fieldseq;
    uint8_t hdr[176];
    uint32_t ctx_id;
    int32_t op_rate, op_rate_adaptive, priority;
    uint32_t codec_fmt;
    int32_t target_freq;
    uint32_t is_active;
    uint64_t vp_mode_src_buf[2];
};

_Static_assert(sizeof(struct tbvdec_share_obj) == 72, "share_obj");
_Static_assert(sizeof(struct tbvdec_mem_op) == 64, "mem_op");
_Static_assert(sizeof(struct tbvdec_ap_set_param) == 64, "set_param");
_Static_assert(sizeof(struct tbvdec_ipi_fb) == 40, "ipi_fb");
_Static_assert(__builtin_offsetof(struct tbvdec_vsi, dec_params) == 3632, "vsi.dec_params");
_Static_assert(__builtin_offsetof(struct tbvdec_vsi, dec) == 3720, "vsi.dec");
_Static_assert(__builtin_offsetof(struct tbvdec_vsi, pic) == 3920, "vsi.pic");
_Static_assert(__builtin_offsetof(struct tbvdec_vsi, ctx_id) == 12008, "vsi.ctx_id");
_Static_assert(sizeof(struct tbvdec_vsi) == 12056, "vsi.size");

static const struct tbvcp_pin_desc tbvcp_send_pins[] = {
    { TBVCP_IPI_OUT_VDEC_1, 0, 18 },
    { TBVCP_IPI_C_SLEEP_0, 1, 2 },
    { TBVCP_IPI_OUT_TEST_0, 1, 2 },
    { TBVCP_IPI_OUT_MMDVFS, 1, 2 },
    { TBVCP_IPI_OUT_MMQOS, 1, 2 },
    { TBVCP_IPI_OUT_MMDEBUG, 1, 2 },
    { TBVCP_IPI_HWVOTER_DEBUG, 1, 4 },
    { TBVCP_IPI_OUT_VENC_0, 2, 18 },
    { TBVCP_IPI_OUT_MPOOL_0, 2, 4 },
    { TBVCP_IPI_C_SLEEP_1, 3, 2 },
    { TBVCP_IPI_OUT_TEST_1, 3, 2 },
    { TBVCP_IPI_OUT_LOGGER_CTRL, 3, 6 },
    { TBVCP_IPI_OUT_VCPCTL_1, 3, 2 },
    { TBVCP_IPI_OUT_MPOOL_1, 4, 4 },
};

static const struct tbvcp_pin_desc tbvcp_recv_pins[] = {
    { TBVCP_IPI_IN_VDEC_1, 0, 18 },
    { TBVCP_IPI_C_SLEEP_0, 1, 1 },
    { TBVCP_IPI_IN_ERROR_INFO_0, 1, 10 },
    { TBVCP_IPI_IN_READY_0, 1, 1 },
    { TBVCP_IPI_IN_RAM_DUMP_0, 1, 2 },
    { TBVCP_IPI_IN_MMDVFS, 1, 2 },
    { TBVCP_IPI_IN_MMQOS, 1, 2 },
    { TBVCP_IPI_IN_MMDEBUG, 1, 2 },
    { TBVCP_IPI_HWVOTER_DEBUG, 1, 4 },
    { TBVCP_IPI_IN_VENC_0, 2, 18 },
    { TBVCP_IPI_IN_MPOOL_0, 2, 4 },
    { TBVCP_IPI_C_SLEEP_1, 3, 1 },
    { TBVCP_IPI_IN_ERROR_INFO_1, 3, 10 },
    { TBVCP_IPI_IN_LOGGER_CTRL, 3, 6 },
    { TBVCP_IPI_IN_READY_1, 3, 1 },
    { TBVCP_IPI_IN_RAM_DUMP_1, 3, 2 },
    { TBVCP_IPI_IN_MPOOL_1, 4, 4 },
};

struct tbvdec_disp_item {
    uint32_t fb_idx;
    uint32_t frame_type;
    uint64_t timestamp;
};

static lck_grp_t *vcp_lck_grp;
static lck_mtx_t *vcp_lock;
static vm_offset_t vcp_sram, vcp_cfg, vcp_core0, vcp_topck, vcp_hwv;
static vm_offset_t vcp_vdecsoc, vcp_vdecsys, vcp_larb4, vcp_larb5, vcp_diommu;
static vm_offset_t vcp_mbox[TBVCP_MBOX_COUNT];
static vm_offset_t vcp_shm_kva, vdec_pool_kva;
static uint64_t vcp_shm_pa, vcp_shm_iova, vdec_pool_pa, vdec_sw_iova, vdec_hw_iova;
static struct tbvcp_slot vcp_send_slot[TBVCP_IPI_COUNT], vcp_recv_slot[TBVCP_IPI_COUNT];
static int vcp_layout_ready, vcp_running, vcp_ready_seen, vcp_pd_was_off, vcp_diommu_ready;
static int vcp_reset_cycled, vcp_mmd_inited, vdec_shm_inited, venc_shm_inited;
static uint32_t vcp_ready_size, vcp_log_sram_off, vcp_sv_cfg20;
static uint32_t vcp_sv_diommu_048, vcp_sv_diommu_110;
static int vcp_probe_state;

/* Forward declarations for tb375fc_venc.h (included below) */
static int venc_sess_open, venc_powered;
static void tbvenc_handle_rx(const uint32_t *words, unsigned nwords);
static void tbvenc_session_close_locked(void);
static void tbvenc_dev_register(void);

/* Active VDEC session state */
static int vdec_sess_open, vdec_dev_opened, vdec_hdr_parsed, vdec_powered;
static uint32_t vdec_pool_size, vdec_pool_off, vdec_work_cnt;
static uint32_t vdec_bs_off[TBVDEC_BS_SLOTS], vdec_bs_seq;
static int vdec_cmd_done, vdec_cmd_status, vdec_res_done, vdec_res_status;
static uint32_t vdec_cmd_rx_id, vdec_codec_target = TBVDEC_CODEC_H264, vdec_codec_fourcc = TBVDEC_FOURCC_H264;
static uint64_t vdec_inst_addr;
static struct tbvdec_vsi *vdec_vsi;
static uint32_t vdec_pic_w, vdec_pic_h, vdec_buf_w, vdec_buf_h, vdec_fourcc, vdec_dpb_sz;

/* Tier 1b dynamic large work buffers (>256 KiB, freed on session close) */
struct tbvdec_dyn_work {
    vm_offset_t kva;
    uint32_t size;
    uint32_t nsec;
    uint64_t slot_iova;
};
static struct tbvdec_dyn_work vdec_dyn[TBVDEC_MAX_DYN_WORK];
static uint32_t vdec_dyn_cnt;
static uint64_t vdec_dyn_sw_cur, vdec_dyn_hw_cur;

/* Tier 2 per-frame-buffer DMA allocations */
static vm_offset_t vdec_fb_kva[TBVDEC_MAX_FBS];
static uint64_t vdec_fb_pa[TBVDEC_MAX_FBS], vdec_fb_iova[TBVDEC_MAX_FBS];
static uint32_t vdec_fb_nsec[TBVDEC_MAX_FBS], vdec_fb_state[TBVDEC_MAX_FBS];
static uint32_t vdec_fb_luma, vdec_fb_total, vdec_fb_cnt, vdec_fw_fb_cnt;

/* Display output FIFO + NV12 detile staging buffer */
static struct tbvdec_disp_item vdec_disp_q[64];
static uint32_t vdec_disp_head, vdec_disp_tail, vdec_disp_cnt;
static vm_offset_t vdec_nv12_kva;
static uint32_t vdec_nv12_cap;

static inline uint32_t vcp_rd32(vm_offset_t b, uint32_t o) { return *(volatile uint32_t *)(b + o); }
static inline void vcp_wr32(vm_offset_t b, uint32_t o, uint32_t v) { *(volatile uint32_t *)(b + o) = v; __asm__ volatile("dsb sy" ::: "memory"); }
static inline uint32_t vcp_pack_iova(uint64_t iova) { return (uint32_t)iova | (uint32_t)((iova >> 32) & 0xfULL); }

static uint32_t
tbvdec_codec_to_fourcc(uint32_t codec_id)
{
    switch (codec_id) {
    case TBVDEC_CODEC_H264: return TBVDEC_FOURCC_H264;
    case TBVDEC_CODEC_HEVC: return TBVDEC_FOURCC_HEVC;
    case TBVDEC_CODEC_VP9:  return TBVDEC_FOURCC_VP9;
    case TBVDEC_CODEC_AV1:  return TBVDEC_FOURCC_AV1;
    default: return 0;
    }
}

static uint32_t tbvdec_crc_tab[256];
static int tbvdec_crc_ready;

static uint32_t
tbvdec_crc32(const uint8_t *buf, uint32_t len)
{
    if (!tbvdec_crc_ready) {
        for (uint32_t i = 0; i < 256u; i++) {
            uint32_t c = i;
            for (int b = 0; b < 8; b++)
                c = (c >> 1) ^ (0xedb88320u & -(c & 1u));
            tbvdec_crc_tab[i] = c;
        }
        tbvdec_crc_ready = 1;
    }
    uint32_t crc = 0xffffffffu;
    for (uint32_t i = 0; i < len; i++)
        crc = (crc >> 8) ^ tbvdec_crc_tab[(crc ^ buf[i]) & 0xffu];
    return crc ^ 0xffffffffu;
}

/*
 * Detile one horizontal strip of MediaTek MM21 (16x32 luma / 16x16 chroma tiles)
 * into a linear NV12 strip with arbitrary dst_stride. Processes 4 adjacent tiles
 * (64 bytes = 1 full ARM64 cacheline) per inner pass to avoid L1D write-thrash.
 */
static void
tbvdec_detile_mm21_strip(uint8_t *dst, const uint8_t *src,
    uint32_t buf_w, uint32_t pic_w, uint32_t rows, uint32_t block, uint32_t dst_stride)
{
    uint32_t cols = buf_w / 16u;
    uint32_t full_cols = pic_w / 16u;
    if (full_cols > cols) full_cols = cols;
    uint32_t tile_bytes = block * 16u;
    uint32_t x = 0;

    for (; x + 4u <= full_cols; x += 4u) {
        const uint8_t *s0 = src;
        const uint8_t *s1 = src + tile_bytes;
        const uint8_t *s2 = src + 2u * tile_bytes;
        const uint8_t *s3 = src + 3u * tile_bytes;
        uint8_t *out = dst + x * 16u;
        for (uint32_t i = 0; i < rows; i++) {
            uint64_t a0, b0, a1, b1, a2, b2, a3, b3;
            memcpy(&a0, s0, 8u); memcpy(&b0, s0 + 8u, 8u);
            memcpy(&a1, s1, 8u); memcpy(&b1, s1 + 8u, 8u);
            memcpy(&a2, s2, 8u); memcpy(&b2, s2 + 8u, 8u);
            memcpy(&a3, s3, 8u); memcpy(&b3, s3 + 8u, 8u);
            memcpy(out +  0u, &a0, 8u); memcpy(out +  8u, &b0, 8u);
            memcpy(out + 16u, &a1, 8u); memcpy(out + 24u, &b1, 8u);
            memcpy(out + 32u, &a2, 8u); memcpy(out + 40u, &b2, 8u);
            memcpy(out + 48u, &a3, 8u); memcpy(out + 56u, &b3, 8u);
            out += dst_stride;
            s0 += 16u; s1 += 16u; s2 += 16u; s3 += 16u;
        }
        src += 4u * tile_bytes;
    }
    for (; x < cols; x++) {
        uint32_t xoff = x * 16u;
        if (xoff + 16u <= pic_w) {
            uint8_t *out = dst + xoff;
            const uint8_t *s = src;
            for (uint32_t i = 0; i < rows; i++) {
                uint64_t a, b;
                memcpy(&a, s, 8u);
                memcpy(&b, s + 8u, 8u);
                memcpy(out, &a, 8u);
                memcpy(out + 8u, &b, 8u);
                out += dst_stride;
                s += 16u;
            }
        } else if (xoff < pic_w) {
            uint32_t w = pic_w - xoff;
            uint8_t *out = dst + xoff;
            for (uint32_t i = 0; i < rows; i++)
                memcpy(out + i * dst_stride, src + i * 16u, w);
        }
        src += tile_bytes;
    }
}

/* Detile full MediaTek MM21 plane into cropped linear NV12 plane */
static void
tbvdec_detile_mm21_crop(uint8_t *dst, const uint8_t *src,
    uint32_t buf_w, uint32_t buf_h, uint32_t pic_w, uint32_t pic_h, uint32_t block)
{
    uint32_t strip_src_bytes = (buf_w / 16u) * block * 16u;
    for (uint32_t y = 0; y < buf_h; y += block) {
        if (y >= pic_h) break;
        uint32_t rows = (y + block <= pic_h) ? block : (pic_h - y);
        tbvdec_detile_mm21_strip(dst + y * pic_w, src, buf_w, pic_w, rows, block, pic_w);
        src += strip_src_bytes;
    }
}

static void
tbvcp_init_layout(void)
{
    if (vcp_layout_ready) return;
    memset(vcp_send_slot, 0, sizeof(vcp_send_slot));
    memset(vcp_recv_slot, 0, sizeof(vcp_recv_slot));
    for (unsigned m = 0; m < TBVCP_MBOX_COUNT; m++) {
        unsigned pin = 0;
        for (unsigned i = 0; i < sizeof(tbvcp_send_pins) / sizeof(tbvcp_send_pins[0]); i++) {
            if (tbvcp_send_pins[i].mbox != m) continue;
            vcp_send_slot[tbvcp_send_pins[i].ipi] = (struct tbvcp_slot){ (uint8_t)m, (uint8_t)pin, tbvcp_send_pins[i].words, 1 };
            pin += (tbvcp_send_pins[i].words + 1u) / 2u;
        }
        for (unsigned i = 0; i < sizeof(tbvcp_recv_pins) / sizeof(tbvcp_recv_pins[0]); i++) {
            if (tbvcp_recv_pins[i].mbox != m) continue;
            vcp_recv_slot[tbvcp_recv_pins[i].ipi] = (struct tbvcp_slot){ (uint8_t)m, (uint8_t)pin, tbvcp_recv_pins[i].words, 1 };
            pin += (tbvcp_recv_pins[i].words + 1u) / 2u;
        }
    }
    vcp_layout_ready = 1;
}

static void
tbvdec_diommu_flush(void)
{
    if (vcp_diommu_ready && vcp_diommu) {
        vcp_wr32(vcp_diommu, 0x02cu, 3u);
        vcp_wr32(vcp_diommu, 0x020u, 2u);
    }
}

static void
tbvdec_setup_disp_iommu(void)
{
    if (vcp_diommu_ready || !vcp_diommu || !cam_iommu_ready) return;
    vcp_sv_diommu_048 = vcp_rd32(vcp_diommu, 0x048u);
    vcp_sv_diommu_110 = vcp_rd32(vcp_diommu, 0x110u);
    uint64_t sec_r = cam_smc4(0xC2000514ULL, (0ULL << 16) | (4ULL << 8) | 0ULL, 0, 0);
    uint32_t ttbr = (uint32_t)(cam_pt_pa & 0xfffffff0u) | (uint32_t)((cam_pt_pa >> 32) & 0x7u);
    vcp_wr32(vcp_diommu, 0x110u, vcp_sv_diommu_110 | (1u << 3));
    vcp_wr32(vcp_diommu, 0x048u, vcp_sv_diommu_048 & ~((1u << 1) | (1u << 17)));
    vcp_wr32(vcp_diommu, 0x000u, ttbr);
    vcp_wr32(vcp_diommu, 0x02cu, 3u);
    vcp_wr32(vcp_diommu, 0x020u, 2u);
    vcp_diommu_ready = 1;
    printf("tb375fc-vdec: disp_iommu ready sec=%lld rb=0x%x\n",
        (long long)sec_r, vcp_rd32(vcp_diommu, 0x000u));
}

static int
tbvdec_ensure_pool(void)
{
    if (!vdec_pool_kva) {
        if (kmem_alloc_contig(kernel_map, &vdec_pool_kva, TBVDEC_POOL_SIZE, PAGE_MASK, 0, 0,
                KMA_KOBJECT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) return ENOMEM;
        vdec_pool_size = TBVDEC_POOL_SIZE;
        vdec_pool_pa = kvtophys(vdec_pool_kva);
        memset((void *)vdec_pool_kva, 0, vdec_pool_size);
        cam_cache_civac(vdec_pool_kva, vdec_pool_size);
        unsigned nsec = (vdec_pool_size >> 20) + 1u;
        int e1 = tbcam_miommu_map_sections(TBVDEC_SW_IOVA_BASE, vdec_pool_pa, nsec);
        int e2 = tbcam_miommu_map_sections(TBVDEC_HW_IOVA_BASE, vdec_pool_pa, nsec);
        if (e1 || e2) return e1 ? e1 : e2;
        vdec_sw_iova = TBVDEC_SW_IOVA_BASE + (vdec_pool_pa & 0xfffffULL);
        vdec_hw_iova = TBVDEC_HW_IOVA_BASE + (vdec_pool_pa & 0xfffffULL);
        printf("tb375fc-vdec: pool pa=0x%llx sw=0x%llx hw=0x%llx size=0x%x\n",
            (unsigned long long)vdec_pool_pa, (unsigned long long)vdec_sw_iova,
            (unsigned long long)vdec_hw_iova, vdec_pool_size);
    }
    tbvdec_setup_disp_iommu();
    tbvdec_diommu_flush();
    return 0;
}

static int
tbvcp_map_hw(void)
{
    tbvcp_init_layout();
    if (!vcp_sram) vcp_sram = ml_io_map(TBVCP_SRAM_PHYS, TBVCP_SRAM_SIZE);
    if (!vcp_cfg) vcp_cfg = ml_io_map(TBVCP_CFG_PHYS, 0x1000);
    if (!vcp_core0) vcp_core0 = ml_io_map(TBVCP_CORE0_PHYS, 0x1000);
    if (!vcp_topck) vcp_topck = ml_io_map(TBVCP_TOPCK_PHYS, 0x1000);
    if (!vcp_hwv) vcp_hwv = ml_io_map(TBVCP_HWV_PHYS, 0x2000);
    if (!vcp_vdecsoc) vcp_vdecsoc = ml_io_map(TBVCP_VDECSOC_PHYS, 0x1000);
    if (!vcp_vdecsys) vcp_vdecsys = ml_io_map(TBVCP_VDECSYS_PHYS, 0x1000);
    if (!vcp_larb4) vcp_larb4 = ml_io_map(TBVCP_LARB4_PHYS, 0x1000);
    if (!vcp_larb5) vcp_larb5 = ml_io_map(TBVCP_LARB5_PHYS, 0x1000);
    if (!vcp_diommu) vcp_diommu = ml_io_map(TBVCP_DIOMMU_PHYS, 0x1000);
    for (unsigned i = 0; i < TBVCP_MBOX_COUNT; i++) {
        if (!vcp_mbox[i]) vcp_mbox[i] = ml_io_map(TBVCP_MBOX0_PHYS + i * 0x1000u, 0x1000);
        if (!vcp_mbox[i]) return ENOMEM;
    }
    if (!vcp_sram || !vcp_cfg || !vcp_core0 || !vcp_topck || !vcp_hwv ||
        !vcp_vdecsoc || !vcp_vdecsys || !vcp_larb4 || !vcp_larb5 || !vcp_diommu)
        return ENOMEM;
    if (!vcp_shm_kva) {
        if (kmem_alloc_contig(kernel_map, &vcp_shm_kva, TBVCP_SHM_SIZE, PAGE_MASK, 0, 0,
                KMA_KOBJECT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) return ENOMEM;
        vcp_shm_pa = kvtophys(vcp_shm_kva);
        memset((void *)vcp_shm_kva, 0, TBVCP_SHM_SIZE);
        cam_cache_civac(vcp_shm_kva, TBVCP_SHM_SIZE);
        int err = tbcam_miommu_map_sections(TBVCP_SHM_IOVA_BASE, vcp_shm_pa, (TBVCP_SHM_SIZE >> 20) + 1u);
        if (err) return err;
        vcp_shm_iova = TBVCP_SHM_IOVA_BASE + (vcp_shm_pa & 0xfffffULL);
        printf("tb375fc-vcp: shm pa=0x%llx iova=0x%llx size=0x%x\n",
            (unsigned long long)vcp_shm_pa, (unsigned long long)vcp_shm_iova, TBVCP_SHM_SIZE);
    }
    return 0;
}

static uint32_t
tbvdec_pool_alloc(uint32_t len, uint32_t pad)
{
    if (!vdec_pool_kva) return 0xffffffffu;
    uint32_t sz = (len + pad + 4095u) & ~4095u;
    if (vdec_pool_off + sz > vdec_pool_size) return 0xffffffffu;
    uint32_t off = vdec_pool_off;
    vdec_pool_off += sz;
    memset((void *)(vdec_pool_kva + off), 0, sz);
    cam_cache_civac(vdec_pool_kva + off, sz);
    return off;
}

static void
tbvdec_unmap_range(uint64_t slot_iova, uint32_t nsec)
{
    if (!cam_iommu_ready || !cam_pt_va || !nsec) return;
    uint32_t slot = (uint32_t)(slot_iova >> 20);
    uint32_t *l1 = (uint32_t *)cam_pt_va;
    for (uint32_t s = 0; s < nsec; s++) l1[slot + s] = 0;
    cam_cache_civac(cam_pt_va + (vm_offset_t)slot * 4u, nsec * 4u + 64u);
    if (cam_hyp_en == 1) {
        uint64_t end_iova = slot_iova + ((uint64_t)nsec << 20) - 1ULL;
        (void)cam_smc4(0xbb00ffa7ULL, (uint64_t)tbcam_tlb_addr(slot_iova),
            (uint64_t)tbcam_tlb_addr(end_iova), 0);
    }
}

static void
tbvdec_free_dyn_work(void)
{
    for (uint32_t i = 0; i < vdec_dyn_cnt; i++) {
        if (vdec_dyn[i].kva) {
            tbvdec_unmap_range(vdec_dyn[i].slot_iova, vdec_dyn[i].nsec);
            kmem_free(kernel_map, vdec_dyn[i].kva, vdec_dyn[i].size);
            vdec_dyn[i].kva = 0;
        }
    }
    vdec_dyn_cnt = 0;
    vdec_dyn_sw_cur = TBVDEC_DYN_SW_BASE;
    vdec_dyn_hw_cur = TBVDEC_DYN_HW_BASE;
    if (cam_iommu_ready && cam_miommu) {
        cam_wr32(cam_miommu, 0x02c, 3u);
        cam_wr32(cam_miommu, 0x020, 2u);
    }
    tbvdec_diommu_flush();
}

static int
tbvdec_alloc_work(uint32_t type, uint32_t len, uint64_t *out_iova)
{
    uint32_t pad = (type == TBVDEC_MEM_SW) ? 256u : 0u;
    uint32_t sz = (len + pad + 4095u) & ~4095u;
    if (sz <= 256u * 1024u) {
        uint32_t off = tbvdec_pool_alloc(len, pad);
        if (off != 0xffffffffu) {
            *out_iova = ((type == TBVDEC_MEM_SW) ? vdec_sw_iova : vdec_hw_iova) + off;
            return 0;
        }
    }
    if (vdec_dyn_cnt >= TBVDEC_MAX_DYN_WORK) return ENOSPC;
    vm_offset_t kva = 0;
    if (kmem_alloc_contig(kernel_map, &kva, sz, PAGE_MASK, 0, 0,
            KMA_KOBJECT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) return ENOMEM;
    uint64_t pa = kvtophys(kva);
    memset((void *)kva, 0, sz);
    cam_cache_civac(kva, sz);
    uint32_t nsec = (sz + (uint32_t)(pa & 0xfffffULL) + 0xfffffu) >> 20;
    uint64_t *cur = (type == TBVDEC_MEM_SW) ? &vdec_dyn_sw_cur : &vdec_dyn_hw_cur;
    uint64_t lim = (type == TBVDEC_MEM_SW) ? TBVDEC_DYN_SW_LIMIT : TBVDEC_DYN_HW_LIMIT;
    if (*cur + ((uint64_t)nsec << 20) > lim) {
        kmem_free(kernel_map, kva, sz);
        return ENOMEM;
    }
    uint64_t slot_iova = *cur;
    if (tbcam_miommu_map_sections(slot_iova, pa, nsec)) {
        kmem_free(kernel_map, kva, sz);
        return EIO;
    }
    tbvdec_diommu_flush();
    *cur += ((uint64_t)nsec << 20);
    vdec_dyn[vdec_dyn_cnt++] = (struct tbvdec_dyn_work){ kva, sz, nsec, slot_iova };
    *out_iova = slot_iova + (pa & 0xfffffULL);
    return 0;
}

static void
tbvdec_free_fbs(void)
{
    for (uint32_t i = 0; i < TBVDEC_MAX_FBS; i++) {
        if (vdec_fb_kva[i]) {
            uint64_t slot_iova = TBVDEC_FB_IOVA_BASE + (uint64_t)i * TBVDEC_FB_IOVA_STRIDE;
            tbvdec_unmap_range(slot_iova, vdec_fb_nsec[i]);
            kmem_free(kernel_map, vdec_fb_kva[i], vdec_fb_total);
            vdec_fb_kva[i] = 0;
            vdec_fb_pa[i] = 0;
            vdec_fb_iova[i] = 0;
            vdec_fb_nsec[i] = 0;
            vdec_fb_state[i] = 0;
        }
    }
    if (cam_iommu_ready && cam_miommu) {
        cam_wr32(cam_miommu, 0x02c, 3u);
        cam_wr32(cam_miommu, 0x020, 2u);
    }
    tbvdec_diommu_flush();
    vdec_fb_cnt = 0;
    vdec_fw_fb_cnt = 0;
    vdec_disp_head = vdec_disp_tail = vdec_disp_cnt = 0;
}

static int
tbvdec_alloc_fbs(uint32_t nfb, uint32_t luma_sz, uint32_t chroma_sz)
{
    tbvdec_free_fbs();
    if (nfb > TBVDEC_MAX_FBS) nfb = TBVDEC_MAX_FBS;
    vdec_fb_luma = (luma_sz + 4095u) & ~4095u;
    vdec_fb_total = vdec_fb_luma + ((chroma_sz + 4095u) & ~4095u);
    if (vdec_fb_total == 0 || vdec_fb_total > TBVDEC_FB_IOVA_STRIDE - (1u << 20)) return EINVAL;

    for (uint32_t i = 0; i < nfb; i++) {
        vm_offset_t kva = 0;
        if (kmem_alloc_contig(kernel_map, &kva, vdec_fb_total, PAGE_MASK, 0, 0,
                KMA_KOBJECT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
            if (i < 4u) { tbvdec_free_fbs(); return ENOMEM; }
            break;
        }
        uint64_t pa = kvtophys(kva);
        memset((void *)kva, 0, vdec_fb_total);
        cam_cache_civac(kva, vdec_fb_total);
        uint32_t nsec = ((vdec_fb_total + (uint32_t)(pa & 0xfffffULL) + 0xfffffu) >> 20);
        uint64_t slot_iova = TBVDEC_FB_IOVA_BASE + (uint64_t)i * TBVDEC_FB_IOVA_STRIDE;
        if (tbcam_miommu_map_sections(slot_iova, pa, nsec)) {
            kmem_free(kernel_map, kva, vdec_fb_total);
            if (i < 4u) { tbvdec_free_fbs(); return EIO; }
            break;
        }
        vdec_fb_kva[i] = kva;
        vdec_fb_pa[i] = pa;
        vdec_fb_iova[i] = slot_iova + (pa & 0xfffffULL);
        vdec_fb_nsec[i] = nsec;
        vdec_fb_state[i] = 0;
        vdec_fb_cnt = i + 1u;
    }
    tbvdec_diommu_flush();
    return vdec_fb_cnt ? 0 : ENOMEM;
}

static int
tbvcp_ipi_send(unsigned ipi, const void *data, unsigned bytes)
{
    if (ipi >= TBVCP_IPI_COUNT || !vcp_send_slot[ipi].valid) return EINVAL;
    const struct tbvcp_slot *s = &vcp_send_slot[ipi];
    if (bytes > s->words * 4u) return EINVAL;
    uint32_t words[20];
    memset(words, 0, sizeof(words));
    memcpy(words, data, bytes);
    vm_offset_t mb = vcp_mbox[s->mbox];
    uint32_t bit = 1u << s->pin;
    for (unsigned t = 0; t < 2000; t++) {
        if (!(vcp_rd32(mb, TBVCP_MBOX_SET) & bit)) break;
        delay(50);
    }
    if (vcp_rd32(mb, TBVCP_MBOX_SET) & bit) return ETIMEDOUT;
    for (unsigned i = 0; i < s->words; i++)
        vcp_wr32(mb, (s->pin * 2u + i) * 4u, words[i]);
    vcp_wr32(mb, TBVCP_MBOX_SET, bit);
    for (unsigned t = 0; t < 2000; t++) {
        if (!(vcp_rd32(mb, TBVCP_MBOX_SET) & bit)) return 0;
        delay(50);
    }
    return ETIMEDOUT;
}

static void
tbvcp_logger_setup(uint32_t sram_off)
{
    uint64_t log_iova = vcp_shm_iova + TBVCP_OFF_LOGGER;
    uint32_t packed = vcp_pack_iova(log_iova);
    if (sram_off <= TBVCP_SRAM_SIZE - 4u && !(sram_off & 3u))
        vcp_wr32(vcp_sram, sram_off, packed);
    uint64_t now_ns = b_uptime_ms() * 1000000ULL;
    uint32_t msg[6] = {
        TBVCP_LOG_IPI_INIT, packed, 0x180000u,
        (uint32_t)(now_ns >> 32), (uint32_t)now_ns, 0u
    };
    int r1 = tbvcp_ipi_send(TBVCP_IPI_OUT_LOGGER_CTRL, msg, sizeof(msg));
    int r2 = -1;
    if (!r1) {
        delay(1500);
        uint32_t en[6] = { TBVCP_LOG_IPI_ENABLE, TBVCP_LOG_ON, 0, 0, 0, 0 };
        r2 = tbvcp_ipi_send(TBVCP_IPI_OUT_LOGGER_CTRL, en, sizeof(en));
        if (!r2) {
            *(volatile uint32_t *)(vcp_shm_kva + TBVCP_OFF_LOGGER + 8u) = 1u;
            cam_cache_civac(vcp_shm_kva + TBVCP_OFF_LOGGER, 64u);
        }
    }
    printf("tb375fc-vcp: logger sram=0x%x iova=0x%llx init=%d enable=%d\n",
        sram_off, (unsigned long long)log_iova, r1, r2);
}

static void
tbvdec_collect_rings(void)
{
    if (!vdec_vsi) return;
    cam_cache_civac((vm_offset_t)vdec_vsi, 3632u);

    struct tbvdec_ring_fb *d = &vdec_vsi->list_disp;
    if (d->read_idx < 64u && d->write_idx < 64u) {
        uint32_t avail = (d->write_idx + 64u - d->read_idx) % 64u;
        if (!avail && d->count == 64u) avail = 64u;
        while (avail--) {
            uint64_t va = d->fb_list[d->read_idx].vdec_fb_va;
            if (va >= TBVDEC_FB_TAG && (va - TBVDEC_FB_TAG) < vdec_fb_cnt && vdec_disp_cnt < 64u) {
                uint32_t idx = (uint32_t)(va - TBVDEC_FB_TAG);
                vdec_fb_state[idx] |= TBVDEC_FB_ST_SHOWN;
                vdec_disp_q[vdec_disp_tail] = (struct tbvdec_disp_item){
                    idx, d->fb_list[d->read_idx].frame_type, d->fb_list[d->read_idx].timestamp
                };
                vdec_disp_tail = (vdec_disp_tail + 1u) % 64u;
                vdec_disp_cnt++;
            }
            d->read_idx = (d->read_idx + 1u) % 64u;
            if (d->count) d->count--;
        }
    }

    struct tbvdec_ring_fb *f = &vdec_vsi->list_free;
    if (f->read_idx < 64u && f->write_idx < 64u) {
        uint32_t avail = (f->write_idx + 64u - f->read_idx) % 64u;
        if (!avail && f->count == 64u) avail = 64u;
        while (avail--) {
            uint64_t va = f->fb_list[f->read_idx].vdec_fb_va;
            if (va >= TBVDEC_FB_TAG && (va - TBVDEC_FB_TAG) < vdec_fb_cnt) {
                uint32_t idx = (uint32_t)(va - TBVDEC_FB_TAG);
                if (vdec_fb_state[idx] & TBVDEC_FB_ST_FW) {
                    vdec_fb_state[idx] &= ~TBVDEC_FB_ST_FW;
                    if (vdec_fw_fb_cnt) vdec_fw_fb_cnt--;
                }
            }
            f->read_idx = (f->read_idx + 1u) % 64u;
            if (f->count) f->count--;
        }
    }

    struct tbvdec_ring_bs *bs = &vdec_vsi->list_free_bs;
    if (bs->read_idx < 64u && bs->write_idx < 64u) {
        uint32_t avail = (bs->write_idx + 64u - bs->read_idx) % 64u;
        if (!avail && bs->count == 64u) avail = 64u;
        while (avail--) {
            bs->read_idx = (bs->read_idx + 1u) % 64u;
            if (bs->count) bs->count--;
        }
    }

    cam_cache_civac((vm_offset_t)vdec_vsi, 3632u);
}

static void
tbvdec_handle_rx(const uint32_t *words, unsigned nwords)
{
    struct tbvdec_share_obj obj;
    memset(&obj, 0, sizeof(obj));
    unsigned copy_bytes = nwords * 4u;
    if (copy_bytes > sizeof(obj)) copy_bytes = sizeof(obj);
    memcpy(&obj, words, copy_bytes);

    uint8_t buf[64];
    memcpy(buf, obj.share_buf, sizeof(buf));
    struct tbvdec_msg_prefix *p = (struct tbvdec_msg_prefix *)buf;
    uint32_t id = p->msg_id;
    uint32_t sz = obj.len < 64u ? obj.len : 64u;

    if ((id & 0xf000u) == 0xb000u) {
        if (id == TBVDEC_VCU_INIT_DONE) {
            struct tbvdec_init_ack *ia = (struct tbvdec_init_ack *)buf;
            vdec_inst_addr = ia->vcu_inst_addr;
        }
        if (id == TBVDEC_VCU_FB_DONE) {
            vdec_res_status = p->status;
            vdec_res_done = 1;
        } else {
            vdec_cmd_rx_id = id;
            vdec_cmd_status = p->status;
            vdec_cmd_done = 1;
        }
        return;
    }

    int32_t ret = 0;
    if (id == TBVDEC_VCU_MEM_ALLOC) {
        struct tbvdec_mem_op *op = (struct tbvdec_mem_op *)buf;
        if (op->mem.type == TBVDEC_MEM_SHM) {
            op->mem.va = TBVDEC_INST_TAG;
            op->mem.pa = vcp_shm_iova + TBVCP_OFF_VDEC;
            op->mem.iova = vcp_shm_iova + TBVCP_OFF_VDEC;
            op->mem.len = TBVCP_SZ_VDEC;
            op->vcp_addr[0] = vcp_pack_iova(vcp_shm_iova + TBVCP_OFF_VDEC_PROP);
            op->vcp_addr[1] = vcp_pack_iova(vcp_shm_iova + TBVCP_OFF_VDEC_LOG);
        } else if (op->mem.type <= TBVDEC_MEM_UBE_HW && op->mem.len > 0) {
            uint64_t iova = 0;
            int aerr = tbvdec_alloc_work(op->mem.type, op->mem.len, &iova);
            if (aerr) {
                printf("tb375fc-vdec: work alloc fail err=%d type=%u len=0x%x dyn=%u\n",
                    aerr, op->mem.type, op->mem.len, vdec_dyn_cnt);
                op->mem.pa = 0; op->mem.iova = 0; ret = -1;
            } else {
                op->mem.va = TBVDEC_WORK_TAG + (++vdec_work_cnt);
                op->mem.pa = iova;
                op->mem.iova = iova;
            }
        } else {
            op->mem.pa = 0; op->mem.iova = 0; ret = -1;
        }
    } else if (id == TBVDEC_VCU_MEM_FREE) {
        ret = 0;
    } else if (id == TBVDEC_VCU_CHECK_CODEC) {
        struct tbvdec_ack *ack = (struct tbvdec_ack *)buf;
        ret = ((uint32_t)ack->codec_id == vdec_codec_target && p->status == 0) ? 0 : -1;
        id = TBVDEC_AP_CHECK_DONE - 0x1000u;
    } else if (id == TBVDEC_VCU_PUT_FB) {
        struct tbvdec_ack *ack = (struct tbvdec_ack *)buf;
        if (!ack->no_need_put) tbvdec_collect_rings();
    } else if (id < TBVDEC_VCU_LOCK_CORE || id > TBVDEC_VCU_UNLOCK_LAT) {
        printf("tb375fc-vdec: RX unknown req msg=0x%x\n", id);
        return;
    }

    p->msg_id = id + 0x1000u;
    p->ctx_id = 1u;
    p->status = ret;
    struct tbvdec_share_obj rep;
    memset(&rep, 0, sizeof(rep));
    rep.id = obj.id;
    rep.len = sz;
    memcpy(rep.share_buf, buf, sz);
    unsigned rep_bytes = (8u + sz + 3u) & ~3u;
    (void)tbvcp_ipi_send(TBVCP_IPI_OUT_VDEC_1, &rep, rep_bytes);
}

static void
tbvcp_poll_mailboxes(void)
{
    for (unsigned m = 0; m < TBVCP_MBOX_COUNT; m++) {
        uint32_t st = vcp_rd32(vcp_mbox[m], TBVCP_MBOX_CLR);
        if (!st) continue;
        uint32_t words[TBVCP_MBOX_WORDS];
        for (unsigned i = 0; i < TBVCP_MBOX_WORDS; i++)
            words[i] = vcp_rd32(vcp_mbox[m], i * 4u);
        vcp_wr32(vcp_mbox[m], TBVCP_MBOX_CLR, st);
        for (unsigned ipi = 0; ipi < TBVCP_IPI_COUNT; ipi++) {
            const struct tbvcp_slot *s = &vcp_recv_slot[ipi];
            if (!s->valid || s->mbox != m || !(st & (1u << s->pin))) continue;
            st &= ~(1u << s->pin);
            const uint32_t *w = &words[s->pin * 2u];
            if (ipi == TBVCP_IPI_IN_READY_0 || ipi == TBVCP_IPI_IN_READY_1) {
                vcp_ready_size = w[0];
                vcp_ready_seen = 1;
                if (w[0] == TBVCP_SRAM_SIZE) vcp_wr32(vcp_cfg, TBVCP_TO_SPM, 0xffu);
                printf("tb375fc-vcp: READY ipi=%u size=0x%x\n", ipi, w[0]);
            } else if (ipi == TBVCP_IPI_IN_LOGGER_CTRL) {
                if (w[0] == TBVCP_LOG_IPI_INIT) vcp_log_sram_off = w[1];
            } else if (ipi == TBVCP_IPI_IN_VDEC_1) {
                tbvdec_handle_rx(w, s->words);
            } else if (ipi == TBVCP_IPI_IN_VENC_0) {
                tbvenc_handle_rx(w, s->words);
            } else if (ipi == TBVCP_IPI_IN_ERROR_INFO_0 || ipi == TBVCP_IPI_IN_ERROR_INFO_1) {
                printf("tb375fc-vcp: RX ERROR ipi=%u w0=0x%x w1=0x%x\n", ipi, w[0], w[1]);
            }
        }
    }
}

static int
tbvcp_power_mm_proc(int on)
{
    if (!lpm_spm || !lpm_ifr || !lpm_vlp) lpm_map_all();
    if (!lpm_spm || !lpm_ifr || !lpm_vlp) return ENOMEM;
    if (on) {
        tb_vcp_active = 1;
        uint32_t ctl = p_r32(lpm_spm, lpm_pds[5].ctl_o);
        if ((ctl & 0xc0000000u) == 0xc0000000u) { vcp_pd_was_off = 0; return 0; }
        vcp_pd_was_off = 1;
        lpm_pd_off_mask |= (1u << 5);
        int r = lpm_pd_on(5) ? EIO : 0;
        if (r) tb_vcp_active = 0;
        return r;
    } else {
        tb_vcp_active = 0;
        if (vcp_pd_was_off) { (void)lpm_pd_off(5); vcp_pd_was_off = 0; }
        return 0;
    }
}

static void
tbvcp_stop(void)
{
    if (!vcp_running) return;
    vcp_wr32(vcp_cfg, TBVCP_GIPC_IN_SET, TBVCP_GIPC_HALT);
    int parked = 0, stopped = 0;
    for (unsigned t = 0; t < 2000; t++) {
        if (vcp_rd32(vcp_core0, TBVCP_CORE_REBOOT_H0) == TBVCP_READY_TO_REBOOT &&
            vcp_rd32(vcp_core0, TBVCP_CORE_REBOOT_H1) == TBVCP_READY_TO_REBOOT) { parked = 1; break; }
        delay(100);
    }
    if (parked) {
        for (unsigned t = 0; t < 500; t++) {
            if (vcp_rd32(vcp_core0, TBVCP_CORE_STATUS) == TBVCP_STATUS_STOPPED) { stopped = 1; break; }
            delay(1000);
        }
    }
    printf("tb375fc-vcp: stop parked=%d stopped=%d sta=0x%x\n",
        parked, stopped, vcp_rd32(vcp_core0, TBVCP_CORE_STATUS));
    delay(20);
    (void)cam_smc4(TBVCP_SMC_CONTROL, TBVCP_OP_RESET_SET, stopped ? 1u : 0u, 0);
    (void)cam_smc4(TBVCP_SMC_DAPC, 0, 0, 0);
    vcp_wr32(vcp_topck, TBVCP_CLK_CFG_20 + 8u, (0x7u << 8) | (1u << 15));
    vcp_wr32(vcp_topck, TBVCP_CLK_CFG_20 + 4u, vcp_sv_cfg20 & ((0x7u << 8) | (1u << 15)));
    vcp_wr32(vcp_topck, TBVCP_CLK_CFG_UPD2, TBVCP_MMUP_UPD_BIT);
    (void)tbvcp_power_mm_proc(0);
    vcp_running = 0;
    vcp_mmd_inited = 0;
    vdec_shm_inited = 0;
    venc_shm_inited = 0;
}

static int
tbvcp_start_once(void)
{
    if (vcp_running) return 0;
    if (tb_stopping) return EBUSY;
    int err = tbvcp_map_hw();
    if (err) return err;

    volatile uint32_t *ctrl = (volatile uint32_t *)(vcp_shm_kva + TBVCP_OFF_LOGGER);
    for (unsigned i = 0; i < 8; i++) ctrl[i] = 0;
    ctrl[0] = TBVCP_LOG_MAGIC; ctrl[1] = 24u;
    ctrl[3] = TBVCP_LOG_INFO_OFF; ctrl[4] = TBVCP_LOG_BUF_OFF; ctrl[5] = TBVCP_LOG_BUF_SIZE;
    cam_cache_civac(vcp_shm_kva + TBVCP_OFF_LOGGER, 64u);

    vcp_sv_cfg20 = vcp_rd32(vcp_topck, TBVCP_CLK_CFG_20);
    vcp_wr32(vcp_topck, TBVCP_CLK_CFG_20 + 8u, (1u << 15));
    vcp_wr32(vcp_topck, TBVCP_CLK_CFG_UPD2, TBVCP_MMUP_UPD_BIT);
    delay(20);

    err = tbvcp_power_mm_proc(1);
    if (err) return err;

    if (cam_smc4(TBVCP_SMC_DAPC, 1, 0, 0)) { (void)tbvcp_power_mm_proc(0); return EIO; }

    vcp_wr32(vcp_topck, TBVCP_CLK_CFG_20 + 8u, (0x7u << 8) | (1u << 15));
    vcp_wr32(vcp_topck, TBVCP_CLK_CFG_UPD2, TBVCP_MMUP_UPD_BIT);
    delay(20);
    vcp_wr32(vcp_topck, TBVCP_CLK_CFG_20 + 4u, (5u << 8));
    vcp_wr32(vcp_topck, TBVCP_CLK_CFG_UPD2, TBVCP_MMUP_UPD_BIT);
    delay(20);

    vcp_wr32(vcp_core0, TBVCP_CORE_SHM_ADDR, vcp_pack_iova(vcp_shm_iova));
    vcp_wr32(vcp_core0, TBVCP_CORE_SHM_SIZE, TBVCP_SHM_SIZE);
    for (unsigned m = 0; m < TBVCP_MBOX_COUNT; m++) {
        uint32_t st = vcp_rd32(vcp_mbox[m], TBVCP_MBOX_CLR);
        if (st) vcp_wr32(vcp_mbox[m], TBVCP_MBOX_CLR, st);
    }

    vcp_ready_seen = 0; vcp_ready_size = 0; vcp_log_sram_off = 0;
    if (cam_smc4(TBVCP_SMC_CONTROL, TBVCP_OP_RESET_RELEASE, 1, 0)) {
        (void)cam_smc4(TBVCP_SMC_DAPC, 0, 0, 0);
        (void)tbvcp_power_mm_proc(0);
        return EIO;
    }
    vcp_running = 1;

    for (unsigned ms = 0; ms < 1000 && !vcp_ready_seen; ms++) {
        tbvcp_poll_mailboxes();
        IOSleep(1);
    }
    if (!vcp_ready_seen) {
        printf("tb375fc-vcp: READY timeout sta=0x%x pc=0x%x\n",
            vcp_rd32(vcp_core0, TBVCP_CORE_STATUS), vcp_rd32(vcp_core0, TBVCP_CORE_MON_PC));
        tbvcp_stop();
        return ETIMEDOUT;
    }
    for (unsigned ms = 0; ms < 50 && !vcp_log_sram_off; ms++) {
        tbvcp_poll_mailboxes();
        IOSleep(1);
    }
    if (vcp_log_sram_off) tbvcp_logger_setup(vcp_log_sram_off);
    IOSleep(100);
    tbvcp_poll_mailboxes();
    return 0;
}

static int
tbvcp_start(void)
{
    int err = tbvcp_start_once();
    if (err) return err;
    /* LK leaves mm-proc without a prior RESET_SET cycle; 1st clean park+reset guarantees MMDVFS IPI works */
    if (!vcp_reset_cycled) {
        tbvcp_stop();
        vcp_reset_cycled = 1;
        err = tbvcp_start_once();
    }
    return err;
}

static int
tbvdec_hwv_pd(uint32_t bit, int on)
{
    uint32_t mask = 1u << bit;
    for (unsigned t = 0; t < 2000; t++) {
        if (vcp_rd32(vcp_hwv, TBVCP_HWV_PD_DONE) & mask) break;
        delay(5);
    }
    if (on) {
        vcp_wr32(vcp_hwv, TBVCP_HWV_PD_SET, mask);
        for (unsigned t = 0; t < 4000; t++) {
            if ((vcp_rd32(vcp_hwv, TBVCP_HWV_PD_DONE) & mask) &&
                (vcp_rd32(vcp_hwv, TBVCP_HWV_PD_EN) & mask) &&
                !(vcp_rd32(vcp_hwv, TBVCP_HWV_PD_SET_STA) & mask)) return 0;
            delay(5);
        }
    } else {
        vcp_wr32(vcp_hwv, TBVCP_HWV_PD_CLR, mask);
        for (unsigned t = 0; t < 4000; t++) {
            if ((vcp_rd32(vcp_hwv, TBVCP_HWV_PD_DONE) & mask) &&
                !(vcp_rd32(vcp_hwv, TBVCP_HWV_PD_EN) & mask) &&
                !(vcp_rd32(vcp_hwv, TBVCP_HWV_PD_CLR_STA) & mask)) return 0;
            delay(5);
        }
    }
    return ETIMEDOUT;
}

static int
tbvdec_hwv_pll(uint32_t bit, int on)
{
    uint32_t mask = 1u << bit;
    if (on) {
        vcp_wr32(vcp_hwv, TBVCP_HWV_PLL_SET, mask);
        for (unsigned t = 0; t < 4000; t++) {
            if ((vcp_rd32(vcp_hwv, TBVCP_HWV_PLL_DONE) & mask) &&
                !(vcp_rd32(vcp_hwv, TBVCP_HWV_PLL_SET_STA) & mask)) return 0;
            delay(5);
        }
    } else {
        vcp_wr32(vcp_hwv, TBVCP_HWV_PLL_CLR, mask);
        for (unsigned t = 0; t < 4000; t++) {
            if ((vcp_rd32(vcp_hwv, TBVCP_HWV_PLL_DONE) & mask) &&
                !(vcp_rd32(vcp_hwv, TBVCP_HWV_PLL_CLR_STA) & mask)) return 0;
            delay(5);
        }
    }
    return ETIMEDOUT;
}

static int
tbvdec_clock_vote(void)
{
    vcp_wr32(vcp_hwv, TBVCP_HWV_CG23_SET, TBVCP_VDEC_MUX_PDN);
    for (unsigned t = 0; t < 20000; t++) {
        if ((vcp_rd32(vcp_hwv, TBVCP_HWV_CG23_SET) & TBVCP_VDEC_MUX_PDN) &&
            (vcp_rd32(vcp_hwv, TBVCP_HWV_CG23_DONE) & TBVCP_VDEC_MUX_PDN) &&
            !(vcp_rd32(vcp_topck, TBVCP_CLK_CFG_13) & TBVCP_VDEC_MUX_PDN)) return 0;
        delay(5);
    }
    return ETIMEDOUT;
}

static int
tbvdec_mmd_send(uint8_t func, uint8_t idx, uint8_t opp)
{
    vm_offset_t mmd_va = vcp_shm_kva + TBVCP_OFF_MMDVFS;
    uint64_t mmd_iova = vcp_shm_iova + TBVCP_OFF_MMDVFS;
    *(volatile uint32_t *)(mmd_va + TBVDEC_MMDVFS_SYNC_DATA) = 0;
    *(volatile uint32_t *)(mmd_va + TBVDEC_MMDVFS_SYNC_FUNC) |= (1u << func);
    cam_cache_civac(mmd_va, 0x1000u);

    struct tbvdec_mmdvfs_ipi slot = {
        func, idx, opp, (uint8_t)((mmd_iova >> 32) & 0xffu), (uint32_t)mmd_iova
    };
    int err = tbvcp_ipi_send(TBVCP_IPI_OUT_MMDVFS, &slot, sizeof(slot));
    if (err) return err;
    for (unsigned t = 0; t < 1000; t++) {
        tbvcp_poll_mailboxes();
        cam_cache_civac(mmd_va, 64u);
        if (*(volatile uint32_t *)(mmd_va + TBVDEC_MMDVFS_SYNC_DATA) & (1u << func)) {
            uint32_t sd = *(volatile uint32_t *)(mmd_va + TBVDEC_MMDVFS_SYNC_DATA);
            *(volatile uint32_t *)(mmd_va + TBVDEC_MMDVFS_SYNC_FUNC) &= ~sd;
            cam_cache_civac(mmd_va, 64u);
            return 0;
        }
        IOSleep(1);
    }
    return ETIMEDOUT;
}

static int
tbvdec_mmd_init(void)
{
    if (vcp_mmd_inited) return 0;
    vm_offset_t mmd_va = vcp_shm_kva + TBVCP_OFF_MMDVFS;
    memset((void *)mmd_va, 0, 0x1000u);
    volatile uint32_t *m = (volatile uint32_t *)mmd_va;
    for (unsigned i = 0; i < 4; i++) {
        m[(0x30u / 4u) + i] = TBVDEC_MMDVFS_MAX_OPP;
        m[(0x40u / 4u) + i] = TBVDEC_MMDVFS_MAX_OPP;
        m[(0x450u / 4u) + i] = TBVDEC_MMDVFS_MAX_OPP;
        m[(0x460u / 4u) + i] = TBVDEC_MMDVFS_MAX_OPP;
        m[(0x470u / 4u) + i] = TBVDEC_MMDVFS_MAX_OPP;
    }
    for (unsigned i = 0; i < 14; i++) m[(0x50u / 4u) + i] = TBVDEC_MMDVFS_MAX_OPP;
    for (unsigned i = 0; i < 16; i++) {
        m[(0x370u / 4u) + i] = TBVDEC_MMDVFS_MAX_OPP;
        m[(0x3b0u / 4u) + i] = TBVDEC_MMDVFS_MAX_OPP;
        m[(0x3f0u / 4u) + i] = TBVDEC_MMDVFS_MAX_OPP;
    }
    for (unsigned i = 0; i < 32; i++) m[(0x1f0u / 4u) + i] = TBVDEC_MMDVFS_MAX_OPP;
    cam_cache_civac(mmd_va, 0x1000u);

    int r1 = tbvdec_mmd_send(TBVDEC_MMDVFS_INIT, TBVDEC_MMDVFS_MAX_OPP, TBVDEC_MMDVFS_MAX_OPP);
    if (r1) return r1;
    *(volatile uint32_t *)(mmd_va + TBVDEC_MMDVFS_MUX_EN) |= (1u << TBVDEC_MMDVFS_MUX_VDEC);
    cam_cache_civac(mmd_va + TBVDEC_MMDVFS_MUX_EN, 64u);
    int r2 = tbvdec_mmd_send(TBVDEC_MMDVFS_CLKMUX, TBVDEC_MMDVFS_MUX_VDEC, 1u);
    if (!r2) vcp_mmd_inited = 1;
    return r2;
}

static int
tbvdec_send_srv(uint32_t srv, const void *msg, unsigned len, uint32_t expect_ack)
{
    struct tbvdec_share_obj obj;
    memset(&obj, 0, sizeof(obj));
    obj.id = srv;
    obj.len = len;
    memcpy(obj.share_buf, msg, len);
    if (srv == TBVDEC_SRV_RESOURCE) {
        vdec_res_done = 0; vdec_res_status = -1;
    } else {
        vdec_cmd_done = 0; vdec_cmd_status = -1; vdec_cmd_rx_id = 0;
    }
    unsigned total = (8u + len + 3u) & ~3u;
    int err = tbvcp_ipi_send(TBVCP_IPI_OUT_VDEC_1, &obj, total);
    if (err) return err;
    /* Busy-poll first 500 us for low-latency replies, then 1 ms sleep up to 2.5 s */
    for (unsigned us = 0; us < 500; us += 10) {
        tbvcp_poll_mailboxes();
        if (srv == TBVDEC_SRV_RESOURCE) {
            if (vdec_res_done) return vdec_res_status ? EIO : 0;
        } else {
            if (vdec_cmd_done) {
                if (vdec_cmd_rx_id != expect_ack || vdec_cmd_status != 0) return EIO;
                return 0;
            }
        }
        delay(10);
    }
    for (unsigned ms = 0; ms < 2500; ms++) {
        tbvcp_poll_mailboxes();
        if (srv == TBVDEC_SRV_RESOURCE) {
            if (vdec_res_done) return vdec_res_status ? EIO : 0;
        } else {
            if (vdec_cmd_done) {
                if (vdec_cmd_rx_id != expect_ack || vdec_cmd_status != 0) return EIO;
                return 0;
            }
        }
        IOSleep(1);
    }
    return ETIMEDOUT;
}

static int
tbvdec_give_fb(uint32_t idx)
{
    if (idx >= vdec_fb_cnt || !vdec_inst_addr) return EINVAL;
    struct tbvdec_ap_set_param fbm;
    memset(&fbm, 0, sizeof(fbm));
    fbm.msg_id = TBVDEC_AP_FRAME_BUFFER;
    fbm.ctx_id = 1u;
    fbm.vcu_inst_addr = vdec_inst_addr;
    struct tbvdec_ipi_fb fb = {
        TBVDEC_FB_TAG + idx,
        vdec_fb_iova[idx],
        vdec_fb_iova[idx] + vdec_fb_luma,
        ~0ULL, 0, idx
    };
    memcpy(fbm.data, &fb, sizeof(fb));
    int err = tbvdec_send_srv(TBVDEC_SRV_RESOURCE, &fbm, sizeof(fbm), TBVDEC_VCU_FB_DONE);
    if (!err) {
        vdec_fb_state[idx] |= TBVDEC_FB_ST_FW;
        vdec_fw_fb_cnt++;
    }
    return err;
}

static void
tbvdec_return_free_fbs(void)
{
    for (uint32_t i = 0; i < vdec_fb_cnt; i++) {
        if (vdec_fb_state[i] == 0)
            (void)tbvdec_give_fb(i);
    }
}

static void
tbvdec_session_close_locked(void)
{
    if (!vdec_sess_open && !vdec_powered) return;
    if (vdec_inst_addr && vcp_running) {
        if (vdec_hdr_parsed) {
            struct tbvdec_ap_set_param none;
            memset(&none, 0, sizeof(none));
            none.msg_id = TBVDEC_AP_FRAME_BUFFER;
            none.ctx_id = 1u;
            none.vcu_inst_addr = vdec_inst_addr;
            (void)tbvdec_send_srv(TBVDEC_SRV_RESOURCE, &none, sizeof(none), TBVDEC_VCU_FB_DONE);
            struct tbvdec_ap_cmd flush = { TBVDEC_AP_RESET, 1u, vdec_inst_addr, 0u, 0u };
            (void)tbvdec_send_srv(TBVDEC_SRV_COMMON, &flush, sizeof(flush), TBVDEC_VCU_RESET_DONE);
            struct tbvdec_ap_set_param sp;
            memset(&sp, 0, sizeof(sp));
            sp.msg_id = TBVDEC_AP_SET_PARAM; sp.ctx_id = 1u; sp.vcu_inst_addr = vdec_inst_addr;
            sp.id = TBVDEC_SET_MMDVFS; sp.data[0] = TBVDEC_MMDVFS_END;
            (void)tbvdec_send_srv(TBVDEC_SRV_COMMON, &sp, sizeof(sp), TBVDEC_VCU_PARAM_DONE);
        }
        struct tbvdec_ap_cmd deinit = { TBVDEC_AP_DEINIT, 1u, vdec_inst_addr, 0u, 0u };
        (void)tbvdec_send_srv(TBVDEC_SRV_COMMON, &deinit, sizeof(deinit), TBVDEC_VCU_DEINIT_DONE);
    }
    vdec_inst_addr = 0;
    vdec_vsi = NULL;
    vdec_hdr_parsed = 0;
    vdec_sess_open = 0;

    if (vdec_powered) {
        (void)tbvdec_clock_vote();
        vcp_wr32(vcp_topck, TBVCP_CLK_CFG_13 + 8u, TBVCP_VDEC_MUX_PDN | TBVCP_VDEC_MUX_MASK);
        vcp_wr32(vcp_topck, TBVCP_CLK_CFG_13 + 4u, TBVCP_VDEC_MUX_MP_D5_D2);
        vcp_wr32(vcp_topck, TBVCP_CLK_CFG_UPD1, TBVCP_VDEC_MUX_UPD);
        delay(300);
        for (unsigned p = 0; p < 11u; p++)
            vcp_wr32(vcp_larb4, 0x380u + p * 4u, 0u);
        for (unsigned p = 0; p < 9u; p++)
            vcp_wr32(vcp_larb5, 0x380u + p * 4u, 0u);
        vcp_wr32(vcp_vdecsys, 0x004u, 0x111u);
        vcp_wr32(vcp_vdecsys, 0x204u, 0x111u);
        vcp_wr32(vcp_vdecsoc, 0x004u, 0x111u);
        vcp_wr32(vcp_vdecsoc, 0x204u, 0x111u);
        (void)tbvdec_hwv_pd(2, 0);
        (void)tbvdec_hwv_pd(1, 0);
        (void)tbvdec_hwv_pll(4, 0);
        vdec_powered = 0;
    }
    if (!venc_sess_open && !venc_powered) tbvcp_stop();
    tbvdec_free_fbs();
    tbvdec_free_dyn_work();
    if (vdec_nv12_kva) {
        kmem_free(kernel_map, vdec_nv12_kva, vdec_nv12_cap);
        vdec_nv12_kva = 0;
        vdec_nv12_cap = 0;
    }
}

static int
tbvdec_session_open_locked(uint32_t codec_id)
{
    uint32_t fcc = tbvdec_codec_to_fourcc(codec_id);
    if (!fcc) return EINVAL;
    if (vdec_sess_open) return EBUSY;

    int err = tbvcp_start();
    if (err) return err;
    err = tbvdec_ensure_pool();
    if (err) { if (!venc_sess_open && !venc_powered) tbvcp_stop(); return err; }

    /* buntOS 0220: DVFSRC_INIT (smc 0) enables DVFSRC and holds Vcore 0.775V + high DRAM OPP */
    if (!ds_map() && !(ds_rd(0x000) & 1u)) {
        (void)ds_smc(0);
        IOSleep(10);
    }

    int r_pd0 = tbvdec_hwv_pd(1, 1);
    int r_pd1 = tbvdec_hwv_pd(2, 1);
    int r_pll = tbvdec_hwv_pll(4, 1);
    int r_vot = tbvdec_clock_vote();
    if (r_pd0 || r_pd1 || r_pll || r_vot) {
        printf("tb375fc-vdec: power fail vde0=%d vde1=%d imgpll=%d vote=%d\n", r_pd0, r_pd1, r_pll, r_vot);
        if (!venc_sess_open && !venc_powered) tbvcp_stop();
        return EIO;
    }
    vcp_wr32(vcp_vdecsoc, 0x000u, 0x111u);
    vcp_wr32(vcp_vdecsoc, 0x200u, 0x111u);
    vcp_wr32(vcp_vdecsys, 0x000u, 0x111u);
    vcp_wr32(vcp_vdecsys, 0x200u, 0x111u);
    for (unsigned p = 0; p < 11u; p++)
        vcp_wr32(vcp_larb4, 0x380u + p * 4u, (vcp_rd32(vcp_larb4, 0x380u + p * 4u) & ~0xf01u) | 1u);
    for (unsigned p = 0; p < 9u; p++)
        vcp_wr32(vcp_larb5, 0x380u + p * 4u, (vcp_rd32(vcp_larb5, 0x380u + p * 4u) & ~0xf01u) | 1u);
    vdec_powered = 1;

    int r_mmd = tbvdec_mmd_init();
    if (!r_mmd) r_vot = tbvdec_clock_vote();
    if (r_mmd || r_vot) {
        printf("tb375fc-vdec: mmd/vote fail mmd=%d vote=%d\n", r_mmd, r_vot);
        tbvdec_session_close_locked();
        return EIO;
    }

    vdec_pool_off = 0; vdec_work_cnt = 0;
    vdec_dyn_cnt = 0;
    vdec_dyn_sw_cur = TBVDEC_DYN_SW_BASE;
    vdec_dyn_hw_cur = TBVDEC_DYN_HW_BASE;
    vdec_vsi = NULL; vdec_inst_addr = 0;
    vdec_hdr_parsed = 0; vdec_bs_seq = 0;
    vdec_pic_w = vdec_pic_h = vdec_buf_w = vdec_buf_h = vdec_fourcc = vdec_dpb_sz = 0;
    vdec_disp_head = vdec_disp_tail = vdec_disp_cnt = 0;

    /* Reserve 2 x 2 MiB ping-pong bitstream buffers at the front of Tier 1 pool */
    for (uint32_t i = 0; i < TBVDEC_BS_SLOTS; i++) {
        vdec_bs_off[i] = tbvdec_pool_alloc(TBVDEC_BS_SLOT_SIZE, 0);
        if (vdec_bs_off[i] == 0xffffffffu) { tbvdec_session_close_locked(); return ENOMEM; }
    }

    if (!vdec_shm_inited) {
        static const char props[] = "vendor.mtk.vdec.frame.layout.debug 1 vendor.mtk.vdec.frame.layout.mode 0";
        memset((void *)(vcp_shm_kva + TBVCP_OFF_VDEC_PROP), 0, 0x400u);
        memcpy((void *)(vcp_shm_kva + TBVCP_OFF_VDEC_PROP), props, sizeof(props));
        memset((void *)(vcp_shm_kva + TBVCP_OFF_VDEC_LOG), 0, 0x400u);
        memset((void *)(vcp_shm_kva + TBVCP_OFF_VDEC), 0, TBVCP_SZ_VDEC);
        cam_cache_civac(vcp_shm_kva + TBVCP_OFF_VDEC_PROP, 0x400u);
        cam_cache_civac(vcp_shm_kva + TBVCP_OFF_VDEC_LOG, 0x400u);
        cam_cache_civac(vcp_shm_kva + TBVCP_OFF_VDEC, TBVCP_SZ_VDEC);
        vdec_shm_inited = 1;
    }

    vdec_codec_target = codec_id;
    vdec_codec_fourcc = fcc;
    struct tbvdec_msg_prefix init = { TBVDEC_AP_INIT, 1u, 0, 0, TBVDEC_INST_TAG };
    int r_init = tbvdec_send_srv(TBVDEC_SRV_COMMON, &init, sizeof(init), TBVDEC_VCU_INIT_DONE);
    if (r_init || !vdec_inst_addr) {
        printf("tb375fc-vdec: codec=%u DEC_INIT fail err=%d inst=0x%llx\n",
            codec_id, r_init, (unsigned long long)vdec_inst_addr);
        tbvdec_session_close_locked();
        return r_init ? r_init : EIO;
    }

    uint64_t vsi_off = (vdec_inst_addr & 0x0fffffffULL) - ((vcp_shm_iova + TBVCP_OFF_VDEC) & 0x0fffffffULL);
    if (vsi_off > TBVCP_SZ_VDEC - sizeof(struct tbvdec_vsi)) {
        tbvdec_session_close_locked();
        return ERANGE;
    }
    vdec_vsi = (struct tbvdec_vsi *)(vcp_shm_kva + TBVCP_OFF_VDEC + vsi_off);
    cam_cache_civac((vm_offset_t)vdec_vsi, sizeof(*vdec_vsi));
    vdec_vsi->dec.fb_num_planes = 2u;
    vdec_sess_open = 1;
    printf("tb375fc-vdec: session open codec=%u (%c%c%c%c) inst=0x%llx work=%u\n",
        codec_id, fcc & 0xff, (fcc >> 8) & 0xff, (fcc >> 16) & 0xff, (fcc >> 24) & 0xff,
        (unsigned long long)vdec_inst_addr, vdec_work_cnt);
    return 0;
}

static int
tbvdec_submit_au_locked(const void *au, uint32_t au_len, uint64_t ts, uint32_t flags, int is_user)
{
    if (!vdec_sess_open || !vdec_vsi) return ENXIO;
    if (!au_len || au_len > TBVDEC_BS_SLOT_SIZE - 256u) return EINVAL;

    uint32_t slot = vdec_bs_seq % TBVDEC_BS_SLOTS;
    vm_offset_t bs_kva = vdec_pool_kva + vdec_bs_off[slot];
    uint64_t bs_iova = vdec_sw_iova + vdec_bs_off[slot];
    if (is_user) {
        int err = copyin((user_addr_t)(uintptr_t)au, (void *)bs_kva, au_len);
        if (err) return err;
    } else {
        memcpy((void *)bs_kva, au, au_len);
    }
    memset((void *)(bs_kva + au_len), 0, 128u);
    cam_cache_civac(bs_kva, au_len + 128u);

    struct tbvdec_ap_start st;
    memset(&st, 0, sizeof(st));
    st.msg_id = TBVDEC_AP_START;
    st.ctx_id = 1u;
    st.vcu_inst_addr = vdec_inst_addr;
    st.data[0] = au_len;
    st.data[1] = TBVDEC_BS_SLOT_SIZE;

    if (!vdec_hdr_parsed) {
        vdec_vsi->dec.vdec_bs_va = TBVDEC_BS_TAG + (vdec_bs_seq++);
        vdec_vsi->dec.bs_dma = bs_iova;
        vdec_vsi->dec.queued_frame_buf_count = 0u;
        vdec_vsi->dec.timestamp = ts;
        cam_cache_civac((vm_offset_t)vdec_vsi, sizeof(*vdec_vsi));

        int r1 = tbvdec_send_srv(TBVDEC_SRV_COMMON, &st, sizeof(st), TBVDEC_VCU_START_DONE);
        cam_cache_civac((vm_offset_t)vdec_vsi, sizeof(*vdec_vsi));
        if (r1) {
            printf("tb375fc-vdec: HDR START fail r1=%d au=%u status=%d\n", r1, au_len, vdec_cmd_status);
            return r1;
        }

        vdec_pic_w = vdec_vsi->pic.pic_w;
        vdec_pic_h = vdec_vsi->pic.pic_h;
        if (vdec_vsi->crop_w > 0 && vdec_vsi->crop_w <= vdec_pic_w) vdec_pic_w = vdec_vsi->crop_w;
        if (vdec_vsi->crop_h > 0 && vdec_vsi->crop_h <= vdec_pic_h) vdec_pic_h = vdec_vsi->crop_h;
        vdec_buf_w = vdec_vsi->pic.buf_w;
        vdec_buf_h = vdec_vsi->pic.buf_h;
        vdec_fourcc = vdec_vsi->pic.fourcc;
        vdec_dpb_sz = vdec_vsi->dec.dpb_sz;
        if (!vdec_buf_w || !vdec_buf_h || !vdec_vsi->pic.fb_sz[0]) {
            printf("tb375fc-vdec: HDR incomplete au=%u pic=%ux%u buf=%ux%u fb0=%u\n",
                au_len, vdec_pic_w, vdec_pic_h, vdec_buf_w, vdec_buf_h, vdec_vsi->pic.fb_sz[0]);
            return 0; /* need more header NALs */
        }

        uint32_t nfb = vdec_dpb_sz + 5u;
        if (nfb < 6u) nfb = 6u;
        if (nfb > TBVDEC_MAX_FBS) nfb = TBVDEC_MAX_FBS;
        int err = tbvdec_alloc_fbs(nfb, vdec_vsi->pic.fb_sz[0], vdec_vsi->pic.fb_sz[1]);
        if (err) {
            printf("tb375fc-vdec: alloc_fbs fail err=%d nfb=%u sz=%u+%u pic=%ux%u\n",
                err, nfb, vdec_vsi->pic.fb_sz[0], vdec_vsi->pic.fb_sz[1], vdec_pic_w, vdec_pic_h);
            return err;
        }
        for (uint32_t i = 0; i < vdec_fb_cnt; i++) {
            err = tbvdec_give_fb(i);
            if (err) return err;
        }

        vdec_vsi->dec_params.frame_size_width = vdec_pic_w;
        vdec_vsi->dec_params.frame_size_height = vdec_pic_h;
        vdec_vsi->dec_params.operating_rate = 60u;
        vdec_vsi->dec_params.dec_param_change |= (1u << 1) | (1u << 7);
        vdec_vsi->ctx_id = 1u;
        vdec_vsi->op_rate = 480;
        vdec_vsi->op_rate_adaptive = 480;
        vdec_vsi->priority = -1;
        vdec_vsi->codec_fmt = vdec_codec_fourcc;
        vdec_vsi->is_active = 1u;
        cam_cache_civac((vm_offset_t)vdec_vsi, sizeof(*vdec_vsi));

        struct tbvdec_ap_set_param sp;
        memset(&sp, 0, sizeof(sp));
        sp.msg_id = TBVDEC_AP_SET_PARAM; sp.ctx_id = 1u; sp.vcu_inst_addr = vdec_inst_addr;
        sp.id = TBVDEC_SET_DEC_PARAMS;
        /* Per buntOS 0222: VP9 answers DEC_PARAMS with an error, ignore return */
        (void)tbvdec_send_srv(TBVDEC_SRV_COMMON, &sp, sizeof(sp), TBVDEC_VCU_PARAM_DONE);
        sp.id = TBVDEC_SET_MMDVFS; sp.data[0] = TBVDEC_MMDVFS_START;
        (void)tbvdec_send_srv(TBVDEC_SRV_COMMON, &sp, sizeof(sp), TBVDEC_VCU_PARAM_DONE);
        vdec_hdr_parsed = 1;
        printf("tb375fc-vdec: HDR pic=%ux%u buf=%ux%u fcc=0x%08x (%c%c%c%c) dpb=%u fbs=%u (%u+%u)\n",
            vdec_pic_w, vdec_pic_h, vdec_buf_w, vdec_buf_h, vdec_fourcc,
            vdec_fourcc & 0xff, (vdec_fourcc >> 8) & 0xff, (vdec_fourcc >> 16) & 0xff, (vdec_fourcc >> 24) & 0xff,
            vdec_dpb_sz, vdec_fb_cnt, vdec_vsi->pic.fb_sz[0], vdec_vsi->pic.fb_sz[1]);
    }

    int r2 = 0;
    for (unsigned retry = 0; retry < 50; retry++) {
        tbvcp_poll_mailboxes();
        tbvdec_collect_rings();
        tbvdec_return_free_fbs();

        vdec_vsi->dec.vdec_bs_va = TBVDEC_BS_TAG + (vdec_bs_seq++);
        vdec_vsi->dec.bs_dma = bs_iova;
        vdec_vsi->dec.queued_frame_buf_count = vdec_fw_fb_cnt;
        vdec_vsi->dec.timestamp = ts;
        cam_cache_civac((vm_offset_t)vdec_vsi, sizeof(*vdec_vsi));

        r2 = tbvdec_send_srv(TBVDEC_SRV_COMMON, &st, sizeof(st), TBVDEC_VCU_START_DONE);
        cam_cache_civac((vm_offset_t)vdec_vsi, sizeof(*vdec_vsi));
        tbvdec_collect_rings();
        tbvdec_return_free_fbs();
        if (!r2 && !(vdec_vsi->dec.vdec_changed_info & (1u << 4))) break;
        if (r2) break;
        IOSleep(2);
    }

    if (!r2 && (flags & 1u)) {
        struct tbvdec_ap_cmd drain = { TBVDEC_AP_RESET, 1u, vdec_inst_addr, 1u, 0u };
        r2 = tbvdec_send_srv(TBVDEC_SRV_COMMON, &drain, sizeof(drain), TBVDEC_VCU_RESET_DONE);
        for (unsigned ms = 0; ms < 100 && vdec_disp_cnt == 0; ms++) {
            tbvcp_poll_mailboxes();
            tbvdec_collect_rings();
            if (vdec_disp_cnt) break;
            IOSleep(1);
        }
    }
    return r2;
}

static int
tbvdec_drain_locked(void)
{
    if (!vdec_sess_open || !vdec_hdr_parsed) return 0;
    struct tbvdec_ap_cmd drain = { TBVDEC_AP_RESET, 1u, vdec_inst_addr, 1u, 0u };
    int r = tbvdec_send_srv(TBVDEC_SRV_COMMON, &drain, sizeof(drain), TBVDEC_VCU_RESET_DONE);
    for (unsigned ms = 0; ms < 20; ms++) {
        tbvcp_poll_mailboxes();
        tbvdec_collect_rings();
        tbvdec_return_free_fbs();
        IOSleep(1);
    }
    return r;
}

static int
tbvdec_pop_frame_locked(struct tbvdec_frame_req *fr, int to_user)
{
    tbvcp_poll_mailboxes();
    tbvdec_collect_rings();
    if (vdec_disp_cnt == 0) return EAGAIN;

    struct tbvdec_disp_item it = vdec_disp_q[vdec_disp_head];
    vdec_disp_head = (vdec_disp_head + 1u) % 64u;
    vdec_disp_cnt--;

    uint32_t idx = it.fb_idx;
    if (idx >= vdec_fb_cnt || !vdec_fb_kva[idx]) return EIO;
    int skip_crc = (fr->frame_type == 0x80000000u || fr->frame_type == 0x80000001u);
    uint32_t dst_ystr  = (fr->frame_type == 0x80000001u && fr->y_crc32  >= vdec_pic_w) ? fr->y_crc32  : vdec_pic_w;
    uint32_t dst_uvstr = (fr->frame_type == 0x80000001u && fr->uv_crc32 >= vdec_pic_w) ? fr->uv_crc32 : vdec_pic_w;
    uint32_t y_bytes   = dst_ystr  * vdec_pic_h;
    uint32_t uv_bytes  = dst_uvstr * (vdec_pic_h / 2u);

    cam_cache_civac(vdec_fb_kva[idx], vdec_fb_total);
    const uint8_t *mm_y  = (const uint8_t *)vdec_fb_kva[idx];
    const uint8_t *mm_uv = (const uint8_t *)(vdec_fb_kva[idx] + vdec_fb_luma);
    int err = 0;

    if (skip_crc && to_user && fr->dst_y && fr->dst_uv &&
        fr->y_cap >= y_bytes && fr->uv_cap >= uv_bytes) {
        /*
         * L2-hot strip detile + immediate copyout: 32-row strip (~120 KiB at 4K) stays
         * resident in L2 cache between detile write and copyout read, halving DRAM traffic
         * and supporting arbitrary CVPixelBuffer row strides with zero extra user copies.
         */
        uint32_t max_str = (dst_ystr > dst_uvstr) ? dst_ystr : dst_uvstr;
        uint32_t strip_need = (32u * max_str + 4095u) & ~4095u;
        if (strip_need > vdec_nv12_cap) {
            if (vdec_nv12_kva) kmem_free(kernel_map, vdec_nv12_kva, vdec_nv12_cap);
            vdec_nv12_kva = 0; vdec_nv12_cap = 0;
            if (kmem_alloc(kernel_map, &vdec_nv12_kva, strip_need, KMA_KOBJECT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS)
                return ENOMEM;
            vdec_nv12_cap = strip_need;
        }
        uint8_t *strip = (uint8_t *)vdec_nv12_kva;
        uint32_t y_src_step  = (vdec_buf_w / 16u) * 32u * 16u;
        uint32_t uv_src_step = (vdec_buf_w / 16u) * 16u * 16u;
        const uint8_t *sy = mm_y;
        for (uint32_t y = 0; y < vdec_pic_h && !err; y += 32u) {
            uint32_t rows = (y + 32u <= vdec_pic_h) ? 32u : (vdec_pic_h - y);
            tbvdec_detile_mm21_strip(strip, sy, vdec_buf_w, vdec_pic_w, rows, 32u, dst_ystr);
            err = copyout(strip, (user_addr_t)(fr->dst_y + (uint64_t)y * dst_ystr), rows * dst_ystr);
            sy += y_src_step;
        }
        const uint8_t *suv = mm_uv;
        uint32_t uv_h = vdec_pic_h / 2u;
        for (uint32_t y = 0; y < uv_h && !err; y += 16u) {
            uint32_t rows = (y + 16u <= uv_h) ? 16u : (uv_h - y);
            tbvdec_detile_mm21_strip(strip, suv, vdec_buf_w, vdec_pic_w, rows, 16u, dst_uvstr);
            err = copyout(strip, (user_addr_t)(fr->dst_uv + (uint64_t)y * dst_uvstr), rows * dst_uvstr);
            suv += uv_src_step;
        }
        fr->y_crc32 = 0u;
        fr->uv_crc32 = 0u;
    } else {
        uint32_t ly_bytes = vdec_pic_w * vdec_pic_h;
        uint32_t luv_bytes = vdec_pic_w * (vdec_pic_h / 2u);
        uint32_t need = (ly_bytes + luv_bytes + 4095u) & ~4095u;
        if (need > vdec_nv12_cap) {
            if (vdec_nv12_kva) kmem_free(kernel_map, vdec_nv12_kva, vdec_nv12_cap);
            vdec_nv12_kva = 0; vdec_nv12_cap = 0;
            if (kmem_alloc(kernel_map, &vdec_nv12_kva, need, KMA_KOBJECT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS)
                return ENOMEM;
            vdec_nv12_cap = need;
        }
        uint8_t *nv_y = (uint8_t *)vdec_nv12_kva;
        uint8_t *nv_uv = nv_y + ly_bytes;
        tbvdec_detile_mm21_crop(nv_y, mm_y, vdec_buf_w, vdec_buf_h, vdec_pic_w, vdec_pic_h, 32u);
        tbvdec_detile_mm21_crop(nv_uv, mm_uv, vdec_buf_w, vdec_buf_h / 2u, vdec_pic_w, vdec_pic_h / 2u, 16u);
        fr->y_crc32  = skip_crc ? 0u : tbvdec_crc32(nv_y, ly_bytes);
        fr->uv_crc32 = skip_crc ? 0u : tbvdec_crc32(nv_uv, luv_bytes);
        if (to_user) {
            if (fr->dst_y && fr->y_cap >= ly_bytes)
                err = copyout(nv_y, (user_addr_t)fr->dst_y, ly_bytes);
            if (!err && fr->dst_uv && fr->uv_cap >= luv_bytes)
                err = copyout(nv_uv, (user_addr_t)fr->dst_uv, luv_bytes);
        }
    }

    fr->timestamp = it.timestamp;
    fr->pic_w = vdec_pic_w;
    fr->pic_h = vdec_pic_h;
    fr->buf_w = vdec_buf_w;
    fr->buf_h = vdec_buf_h;
    fr->frame_type = it.frame_type;
    fr->remaining = vdec_disp_cnt;

    vdec_fb_state[idx] &= ~TBVDEC_FB_ST_SHOWN;
    if (vdec_fb_state[idx] == 0)
        (void)tbvdec_give_fb(idx);
    return err;
}

static int
tbvdec_selftest_h264(void)
{
    int err = tbvdec_session_open_locked(TBVDEC_CODEC_H264);
    if (err) return err;
    uint64_t t0 = b_uptime_ms();
    err = tbvdec_submit_au_locked(tbvdec_sample_h264, sizeof(tbvdec_sample_h264), 2000ULL, 1u, 0);
    struct tbvdec_frame_req fr;
    memset(&fr, 0, sizeof(fr));
    int exact = 0;
    if (!err) {
        int pf = tbvdec_pop_frame_locked(&fr, 0);
        uint64_t dt = b_uptime_ms() - t0;
        if (!pf) {
            exact = (fr.y_crc32 == TBVDEC_SAMPLE_Y_CRC32 && fr.uv_crc32 == TBVDEC_SAMPLE_UV_CRC32);
            const uint8_t *ny = (const uint8_t *)vdec_nv12_kva;
            printf("tb375fc-vdec: PIXEL VERIFY %ux%u dt=%llums Y_crc=0x%08x (exp 0x%08x) UV_crc=0x%08x (exp 0x%08x) exact=%d\n",
                fr.pic_w, fr.pic_h, (unsigned long long)dt,
                fr.y_crc32, TBVDEC_SAMPLE_Y_CRC32, fr.uv_crc32, TBVDEC_SAMPLE_UV_CRC32, exact);
            if (ny && fr.pic_w >= 160u)
                printf("tb375fc-vdec: Y row0 bars=[%u %u %u %u %u %u %u %u]\n",
                    ny[10], ny[30], ny[50], ny[70], ny[90], ny[110], ny[130], ny[150]);
        } else {
            printf("tb375fc-vdec: selftest pop_frame err=%d\n", pf);
        }
    }
    tbvdec_session_close_locked();
    return exact ? 0 : EIO;
}

/* ---- /dev/hakios-vdec character device ---- */
static int
tbvdec_dev_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
    if (tb_stopping) return ENXIO;
    lck_mtx_lock(vcp_lock);
    if (vdec_dev_opened) { lck_mtx_unlock(vcp_lock); return EBUSY; }
    vdec_dev_opened = 1;
    lck_mtx_unlock(vcp_lock);
    return 0;
}

static int
tbvdec_dev_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
    lck_mtx_lock(vcp_lock);
    tbvdec_session_close_locked();
    vdec_dev_opened = 0;
    lck_mtx_unlock(vcp_lock);
    return 0;
}

static int
tbvdec_dev_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int fflag, __unused struct proc *p)
{
    if (tb_stopping) return ENXIO;
    lck_mtx_lock(vcp_lock);
    int err = 0;
    switch (cmd) {
    case TBVDEC_IOC_OPEN: {
        struct tbvdec_open_req *req = (struct tbvdec_open_req *)data;
        err = tbvdec_session_open_locked(req->codec_id);
        break;
    }
    case TBVDEC_IOC_DECODE: {
        struct tbvdec_decode_req *req = (struct tbvdec_decode_req *)data;
        err = tbvdec_submit_au_locked((const void *)(uintptr_t)req->bs_ptr, req->bs_len, req->timestamp, req->flags, 1);
        req->pic_w = vdec_pic_w;
        req->pic_h = vdec_pic_h;
        req->buf_w = vdec_buf_w;
        req->buf_h = vdec_buf_h;
        req->fourcc = vdec_fourcc;
        req->dpb_sz = vdec_dpb_sz;
        req->disp_ready = vdec_disp_cnt;
        req->status = (uint32_t)err;
        break;
    }
    case TBVDEC_IOC_DRAIN: {
        err = tbvdec_drain_locked();
        *(uint32_t *)data = vdec_disp_cnt;
        break;
    }
    case TBVDEC_IOC_FRAME: {
        struct tbvdec_frame_req *req = (struct tbvdec_frame_req *)data;
        err = tbvdec_pop_frame_locked(req, 1);
        break;
    }
    case TBVDEC_IOC_CLOSE:
        tbvdec_session_close_locked();
        break;
    default:
        err = ENOTTY;
        break;
    }
    lck_mtx_unlock(vcp_lock);
    return err;
}

static const struct cdevsw tbvdec_cdevsw = {
    .d_open     = tbvdec_dev_open,
    .d_close    = tbvdec_dev_close,
    .d_read     = eno_rdwrt,
    .d_write    = eno_rdwrt,
    .d_ioctl    = tbvdec_dev_ioctl,
    .d_stop     = eno_stop,
    .d_reset    = eno_reset,
    .d_select   = eno_select,
    .d_mmap     = eno_mmap,
    .d_strategy = eno_strat,
    .d_type     = 0,
};

#include "tb375fc_venc.h"

static void
tbvcp_dev_start(void)
{
    vcp_lck_grp = lck_grp_alloc_init("tb375fc-vdec", LCK_GRP_ATTR_NULL);
    vcp_lock = lck_mtx_alloc_init(vcp_lck_grp, LCK_ATTR_NULL);
    int major = cdevsw_add(-1, &tbvdec_cdevsw);
    if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, 0, 0, 0666, "hakios-vdec") == NULL) {
        printf("tb375fc-vdec: failed to create /dev/hakios-vdec\n");
        return;
    }
    printf("tb375fc-vdec: /dev/hakios-vdec registered (MT6897 VCP+VDEC H.264/HEVC/VP9/AV1)\n");
    tbvenc_dev_register();
}

static void
tbvcp_stop_for_return(void)
{
    if (!vcp_lock) { tbvcp_stop(); return; }
    lck_mtx_lock(vcp_lock);
    tbvenc_session_close_locked();
    tbvdec_session_close_locked();
    if (vcp_diommu_ready && vcp_diommu) {
        vcp_wr32(vcp_diommu, 0x048u, vcp_sv_diommu_048);
        vcp_wr32(vcp_diommu, 0x110u, vcp_sv_diommu_110);
        vcp_wr32(vcp_diommu, 0x02cu, 3u);
        vcp_wr32(vcp_diommu, 0x020u, 2u);
        vcp_diommu_ready = 0;
    }
    lck_mtx_unlock(vcp_lock);
}

static int
tbvcp_probe_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int val = vcp_probe_state;
    int r = sysctl_handle_int(oidp, &val, 0, req);
    if (r || !req->newptr) return r;
    if (!vcp_lock) return ENXIO;
    lck_mtx_lock(vcp_lock);
    int err = 0;
    if (val == 0) {
        tbvdec_session_close_locked();
        vcp_probe_state = 0;
    } else if (val == 1 || val == 2) {
        err = tbvcp_start();
        if (!err && val == 1) tbvcp_stop();
        vcp_probe_state = err ? -err : (val == 2 ? 2 : 0);
    } else if (val == 3) {
        err = tbvdec_selftest_h264();
        vcp_probe_state = err ? -err : 0;
    } else {
        err = EINVAL;
    }
    lck_mtx_unlock(vcp_lock);
    return err;
}
SYSCTL_PROC(_kern, OID_AUTO, tbvcp_probe, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, tbvcp_probe_sysctl, "I", "TB375FC MT6897 VCP/VDEC probe (0=stop,1=vcp,2=keep,3=h264_selftest)");

#endif /* TB375FC_VCP_H */
