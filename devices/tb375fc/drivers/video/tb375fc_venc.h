/*
 * TB375FC MT6897 Hardware Video Encoder (VENC — H.264 / HEVC / HEIF) driver.
 *
 * Included from tb375fc_vcp.h; shares VCP boot/mailboxes, disp_iommu/mdp_iommu
 * 34-bit L1 page table, DVFSRC, and vcp_lock.
 *
 * References:
 *   - work/references/lenovo-mt8792-modules:
 *       drivers/media/platform/mtk-vcodec/venc/venc_vcp_if.c
 *       drivers/media/platform/mtk-vcodec/venc_ipi_msg.h
 *       drivers/media/platform/mtk-vcodec/mtk_vcodec_enc.c
 *       drivers/media/platform/mtk-vcodec/mtk_vcodec_intr.h
 *       drivers/soc/mediatek/mtk-scpsys-mt6897.c (VEN0 0xe5c, VEN1 0xe60)
 *   - work/references/buntos-TB375FC (origin/main):
 *       0013 (CLK_TOP_VENC CLK_CFG_12 + HWV_CG_22), 0054 (VEN0/VEN1),
 *       0104 (vencsys 0x17000000 / vencsys_c1 0x17800000), 0218 (VCP MBOX2 / VENC SHM)
 *   - Live TB375FC DT (/soc/venc@17020000, /smi-larb7@17010000, /smi-larb8@17810000)
 *
 * Strictly on-demand (zero boot impact; powered down on session close and orderly LOS return).
 * Exposes:
 *   - /dev/hakios-venc character device (NV12 -> H.264 / HEVC / HEIF hardware encode up to 4K)
 *   - sysctl kern.tbvenc_probe:
 *       1 = H.264 640x480 NV12 SMPTE 5-frame HW encode + VDEC HW loopback verify
 *       2 = HEVC 1920x1080 NV12 SMPTE 5-frame HW encode + VDEC HW loopback verify
 *       3 = HEVC 3840x2160 NV12 SMPTE 3-frame 4K HW encode benchmark
 *       0 = close any active VENC session
 */

#ifndef TB375FC_VENC_H
#define TB375FC_VENC_H

/* Hardware physical bases (verified against live TB375FC DT) */
#define TBVENC_VENCSYS_PHYS     0x17000000u /* VEN0 clock gates (+4 set=on, +8 clr=off) */
#define TBVENC_LARB7_PHYS       0x17010000u /* VEN0 SMI LARB7 -> mdp_iommu */
#define TBVENC_CORE0_PHYS       0x17020000u /* VENC_SYS core 0 (size 0x6000) */
#define TBVENC_VENCSYS1_PHYS    0x17800000u /* VEN1 clock gates */
#define TBVENC_LARB8_PHYS       0x17810000u /* VEN1 SMI LARB8 -> mdp_iommu */
#define TBVENC_CORE1_PHYS       0x17820000u /* VENC_C1_SYS core 1 (size 0x6000) */
#define TBVENC_SPM_PHYS         0x1c001000u /* SPM power controller */
#define TBVENC_INFRA_PHYS       0x1002c000u /* ifrbus_ao_reg_bus (ifr-bus) bus prot */
#define TBVENC_MMINFRA_PHYS     0x1e800000u /* mminfra_config CG (GCE_D/M, SMI, GCE_26M) */

/* MMINFRA HWV CG voter offsets (clk-mt6897-mmsys.c) */
#define TBVENC_HWV_MM0_SET      0x0058u
#define TBVENC_HWV_MM0_CLR      0x005cu
#define TBVENC_HWV_MM0_DONE     0x1c2cu
#define TBVENC_HWV_MM0_MASK     0x00000007u /* GCE_D(0) | GCE_M(1) | SMI(2) */
#define TBVENC_HWV_MM1_SET      0x0060u
#define TBVENC_HWV_MM1_CLR      0x0064u
#define TBVENC_HWV_MM1_DONE     0x1c30u
#define TBVENC_HWV_MM1_MASK     (1u << 17)  /* GCE_26M(17) */

/* VENC core IRQ registers (mtk_vcodec_intr.h) */
#define TBVENC_IRQ_STATUS_OFF   0x05cu
#define TBVENC_IRQ_ACK_OFF      0x060u

/* Topckgen CLK_TOP_VENC & HWV CG22 (buntOS 0013) */
#define TBVENC_CLK_CFG_12       0x00d0u /* bits[27:24] mux, bit 31 pdn, upd1 bit 20 */
#define TBVENC_MUX_UPD_BIT      (1u << 20)
#define TBVENC_MUX_PDN_BIT      (1u << 31)
#define TBVENC_MUX_MASK         (0xfu << 24)
#define TBVENC_MUX_MAINPLL_D4   (11u << 24) /* 546 MHz (within 0.725V Vcore opp-3) */
#define TBVENC_HWV_CG22_SET     0x00b0u
#define TBVENC_HWV_CG22_CLR     0x00b4u
#define TBVENC_HWV_CG22_DONE    0x1c58u

/* SPM VEN0 / VEN1 & infracfg_ao MMSYS0/MMSYS1 bus prot (mtk-scpsys-mt6897.c) */
#define TBVENC_SPM_VEN0_OFF     0x0e5cu
#define TBVENC_SPM_VEN1_OFF     0x0e60u
#define TBVENC_CG_MASK          ((1u << 0) | (1u << 4) | (1u << 28) | (1u << 31))

/* VCP SHM offsets inside 4 MiB TBVCP_SHM_IOVA_BASE window (buntOS 0218) */
#define TBVCP_OFF_VENC          0x078000u
#define TBVCP_SZ_VENC           0x012000u
#define TBVCP_OFF_VENC_PROP     0x211000u
#define TBVCP_OFF_VENC_LOG      0x213000u

/* VENC IOVA windows (strictly disjoint from Camera 0x04000000 & VDEC 0x08000000..0x1fffffff / 0x142..0x149) */
#define TBVENC_SW_IOVA_BASE     0x14a000000ULL /* 16 MiB Tier 1a SW slab + 4 MiB output BS (VCP 256MB window) */
#define TBVENC_DYN_SW_BASE      0x14b000000ULL /* 48 MiB Tier 1b dynamic SW work */
#define TBVENC_DYN_SW_LIMIT     0x14e000000ULL
#define TBVENC_YUV_IOVA_BASE    0x14e000000ULL /* 32 MiB input NV12 YUV frame (VCP + 34-bit IOMMU accessible) */
#define TBVENC_HW_IOVA_BASE     0x20000000ULL  /* 16 MiB Tier 1a HW slab */
#define TBVENC_DYN_HW_BASE      0x21000000ULL  /* 112 MiB Tier 1b dynamic HW work */
#define TBVENC_DYN_HW_LIMIT     0x28000000ULL
#define TBVENC_POOL_SIZE        (16u * 1024u * 1024u)
#define TBVENC_BS_SLOT_SIZE     (4u * 1024u * 1024u)
#define TBVENC_MAX_DYN_WORK     32u

/* VENC IPI protocol constants (venc_ipi_msg.h, mtk_vcu.h, mtk_vcodec_drv.h) */
#define TBVENC_SRV_COMMON       3u  /* IPI_VENC_COMMON */

#define TBVENC_AP_INIT          0x1000u
#define TBVENC_AP_SET_PARAM     0x1001u
#define TBVENC_AP_ENCODE        0x1002u
#define TBVENC_AP_DEINIT        0x1003u
#define TBVENC_AP_QUERY_CAP     0x1004u

#define TBVENC_VCU_INIT_DONE    0x2000u
#define TBVENC_VCU_PARAM_DONE   0x2001u
#define TBVENC_VCU_ENCODE_DONE  0x2002u
#define TBVENC_VCU_DEINIT_DONE  0x2003u
#define TBVENC_VCU_QUERY_DONE   0x2004u
#define TBVENC_VCU_TRACE        0x2005u

#define TBVENC_VCU_POWER_ON     0x3000u
#define TBVENC_VCU_POWER_OFF    0x3001u
#define TBVENC_VCU_PUT_BUFFER   0x3002u
#define TBVENC_VCU_MEM_ALLOC    0x3003u
#define TBVENC_VCU_MEM_FREE     0x3004u
#define TBVENC_VCU_WAIT_ISR     0x3005u
#define TBVENC_VCU_CHECK_CODEC  0x3006u
#define TBVENC_VCU_GET_BS_BUF   0x3007u
#define TBVENC_VCU_SMI_DUMP     0x3008u
#define TBVENC_VCU_FRAME_DUMP   0x3009u

/* enum venc_set_param_type */
#define TBVENC_SET_PARAM_ENC            0u
#define TBVENC_SET_PARAM_FORCE_INTRA    1u
#define TBVENC_SET_PARAM_BITRATE        2u
#define TBVENC_SET_PARAM_FRAMERATE      3u
#define TBVENC_SET_PARAM_GOP_SIZE       4u
#define TBVENC_SET_PARAM_INTRA_PERIOD   5u
#define TBVENC_SET_PARAM_PREPEND_HDR    7u
#define TBVENC_SET_PARAM_PREPEND_IDR    13u
#define TBVENC_SET_PARAM_MMDVFS         35u

/* enum venc_bs_mode */
#define TBVENC_BS_MODE_SPS              0u
#define TBVENC_BS_MODE_PPS              1u
#define TBVENC_BS_MODE_SEQ_HDR          2u
#define TBVENC_BS_MODE_FRAME            3u
#define TBVENC_BS_MODE_FRAME_FINAL      4u

/* enum mtk_codec_type (mtk_vcodec_drv.h) */
#define TBVENC_CODEC_H264       13u
#define TBVENC_CODEC_H265       14u
#define TBVENC_CODEC_HEIF       15u

/* V4L2 fourccs (mtk-v4l2-vcodec.h) */
#define TBVENC_FOURCC_H264      0x34363248u /* 'H264' */
#define TBVENC_FOURCC_H265      0x35363248u /* 'H265' */
#define TBVENC_FOURCC_HEIF      0x46494548u /* 'HEIF' */
#define TBVENC_YUV_NV12         6u          /* VENC_YUV_FORMAT_NV12 */

#define TBVENC_INST_TAG         0x6275746f65000001ULL
#define TBVENC_BS_TAG           0x6275746f65620000ULL
#define TBVENC_FB_TAG           0x6275746f65660000ULL
#define TBVENC_WORK_TAG         0x6275746f65770000ULL

/* Exact VENC IPI message structs (note: ap_inst_addr BEFORE status, per venc_ipi_msg.h!) */
struct tbvenc_msg_prefix {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t  status;
    uint32_t reserved;
};
struct tbvenc_init_ack {
    struct tbvenc_msg_prefix p;
    uint64_t vcu_inst_addr;
};
struct tbvenc_common_msg {
    struct tbvenc_msg_prefix p;
    int32_t codec_id;
};
struct tbvenc_enc_ack {
    struct tbvenc_msg_prefix p;
    uint32_t state;
    uint32_t is_key_frm;
    uint32_t bs_size;
};
struct tbvenc_waitisr_msg {
    struct tbvenc_msg_prefix p;
    uint32_t irq_status;
    uint32_t timeout;
};
struct tbvenc_mem_op {
    struct tbvenc_msg_prefix p;
    struct tbvdec_mem_obj mem;
    uint32_t vcp_addr[2];
};
struct tbvenc_ap_set_param {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t vcu_inst_addr;
    uint32_t param_id;
    uint32_t data_item;
    uint32_t data[8];
    uint32_t reserved;
};
struct tbvenc_ap_enc {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t vcu_inst_addr;
    uint32_t input_size[3];
    uint32_t bs_size;
    uint32_t data_offset[3];
    uint8_t  fb_num_planes;
    uint8_t  bs_mode;
    uint16_t reserved1;
    uint32_t reserved2;
};
struct tbvenc_ap_deinit {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t vcu_inst_addr;
    uint32_t reserved;
};

/* Exact VENC VSI layout (venc_ipi_msg.h, verified 2808 B on ARM64) */
struct tbvenc_color_desc {
    uint32_t color_primaries, transform_character, matrix_coeffs;
    uint32_t display_primaries_x[3], display_primaries_y[3];
    uint32_t white_point_x, white_point_y;
    uint32_t max_display_mastering_luminance, min_display_mastering_luminance;
    uint32_t max_content_light_level, max_pic_light_level;
    uint32_t is_hdr, full_range, reserved;
};
struct tbvenc_multi_ref { uint32_t v[8]; };
struct tbvenc_vui_info  { uint32_t v[4]; };
struct tbvenc_vis_qual  { int32_t quant, rd; };
struct tbvenc_init_qp   { int32_t enable, qpi, qpp, qpb; };
struct tbvenc_qp_range  { int32_t enable, max, min; };

struct tbvenc_config {
    uint32_t input_fourcc, bitrate, pic_w, pic_h, buf_w, buf_h;
    uint32_t gop_size, intra_period, framerate, profile, level, wfd;
    uint32_t lowlatencywfd, operationrate, scenario, prependheader, bitratemode;
    uint32_t roi_rc_qp, roion, heif_grid_size, resolutionChange, max_w, max_h;
    uint32_t num_b_frame, slbc_ready, slbc_cpu_used_performance;
    uint32_t i_qp, p_qp, b_qp, svp_mode, tsvc, max_qp, min_qp, i_p_qp_delta;
    uint32_t qp_control_mode, frame_level_qp, highquality, dummynal, slbc_addr;
    uint32_t wpp_mode, low_latency_mode, slice_count, hier_ref_layer, hier_ref_type;
    uint32_t temporal_layer_pcount, temporal_layer_bcount, max_ltr_num;
    uint32_t slice_header_spacing, sysram_enable, ctx_id;
    int32_t  priority;
    uint32_t codec_fmt;
    int32_t  target_freq;
    uint32_t target_bw_factor;
    uint8_t  cpu_hint;
    uint32_t reserved;
    struct tbvenc_color_desc color_desc;
    struct tbvenc_multi_ref multi_ref;
    struct tbvenc_vui_info vui_info;
    int32_t  qpvbr_enable, qpvbr_qpthreshold, qpvbr_qpbrratio;
    int32_t  cb_qp_offset, cr_qp_offset, mbrc_tk_spd;
    int32_t  ifrm_q_ltr, pfrm_q_ltr, bfrm_q_ltr;
    struct tbvenc_vis_qual visual_quality;
    struct tbvenc_init_qp init_qp;
    struct tbvenc_qp_range frame_qp_range;
};

struct tbvenc_info {
    uint64_t bs_dma, bs_fd;
    uint64_t fb_dma[8], fb_fd[8];
    uint64_t venc_bs_va, venc_fb_va;
    uint32_t fb_num_planes, index;
    uint64_t timestamp;
    uint64_t input_addr[3];
    uint64_t bs_addr;
    uint32_t qpmap, reserved;
};

struct tbvenc_ring_free {
    uint64_t venc_bs_va_list[64];
    uint64_t venc_fb_va_list[64];
    uint32_t bs_size[64];
    uint32_t is_key_frm[64];
    int32_t  read_idx, write_idx, count, reserved;
    int32_t  is_last_slice[64];
    uint32_t flags[64];
};

struct tbvenc_vsi {
    struct tbvenc_config config;
    uint32_t sizeimage[8];
    struct tbvenc_ring_free list_free;
    struct tbvenc_info venc;
    uint32_t sync_mode, meta_size;
    uint64_t meta_addr;
    uint32_t meta_offset, qpmap_size;
    uint64_t qpmap_addr, dynamicparams_addr;
    uint32_t dynamicparams_size;
    uint64_t general_buf_dma;
    int32_t  general_buf_fd;
    uint32_t general_buf_size;
    uint64_t frame_addr;
    uint32_t reserved;
};

_Static_assert(sizeof(struct tbvenc_msg_prefix) == 24, "venc_prefix");
_Static_assert(sizeof(struct tbvenc_init_ack) == 32, "venc_init_ack");
_Static_assert(sizeof(struct tbvenc_ap_set_param) == 64, "venc_set_param");
_Static_assert(sizeof(struct tbvenc_ap_enc) == 56, "venc_ap_enc");
_Static_assert(sizeof(struct tbvenc_mem_op) == 64, "venc_mem_op");
_Static_assert(__builtin_offsetof(struct tbvenc_vsi, list_free) == 448, "venc_vsi.list_free");
_Static_assert(__builtin_offsetof(struct tbvenc_vsi, venc) == 2512, "venc_vsi.venc");
_Static_assert(__builtin_offsetof(struct tbvenc_vsi, sync_mode) == 2728, "venc_vsi.sync_mode");
_Static_assert(sizeof(struct tbvenc_vsi) == 2808, "venc_vsi.size");

/* /dev/hakios-venc userspace ioctl ABI */
struct tbvenc_open_req {
    uint32_t codec_id;   /* 13=H.264, 14=HEVC, 15=HEIF */
    uint32_t width;
    uint32_t height;
    uint32_t fps;        /* default 30 */
    uint32_t bitrate;    /* bps, 0 = auto */
    uint32_t gop_size;   /* default 30 */
    uint32_t profile;    /* 0 = auto (H.264 High / HEVC Main) */
    uint32_t level;      /* 0 = auto */
    uint32_t flags;      /* bit0: prepend SPS/PPS to IDR (default on if 0) */
    uint32_t buf_w;      /* out: aligned coded width */
    uint32_t buf_h;      /* out: aligned coded height */
    uint32_t hdr_len;    /* out: Annex-B sequence header bytes ready */
};

struct tbvenc_hdr_req {
    uint64_t dst_bs;
    uint32_t bs_cap;
    uint32_t bs_len;     /* out */
};

struct tbvenc_encode_req {
    uint64_t src_y;      /* userspace NV12 Y plane */
    uint64_t src_uv;     /* userspace NV12 UV plane */
    uint32_t y_stride;   /* 0 = width */
    uint32_t uv_stride;  /* 0 = width */
    uint64_t dst_bs;     /* userspace output Annex-B bitstream */
    uint32_t bs_cap;
    uint32_t flags;      /* bit0 = force keyframe (IDR) */
    uint64_t timestamp;
    uint32_t bs_len;     /* out */
    uint32_t is_keyframe;/* out */
    uint32_t encode_us;  /* out */
    uint32_t status;     /* out */
};

#define TBVENC_IOC_OPEN     _IOWR('E', 1, struct tbvenc_open_req)
#define TBVENC_IOC_GET_HDR  _IOWR('E', 2, struct tbvenc_hdr_req)
#define TBVENC_IOC_ENCODE   _IOWR('E', 3, struct tbvenc_encode_req)
#define TBVENC_IOC_CLOSE    _IO('E', 4)

/* VENC hardware mappings & session state (all protected by vcp_lock) */
static vm_offset_t venc_sys, venc_sys1, venc_larb7, venc_larb8;
static vm_offset_t venc_core0, venc_core1, venc_spm, venc_infra, venc_mminfra;
static uint32_t venc_trace_cnt;
static vm_offset_t venc_pool_kva, venc_yuv_kva;
static uint64_t venc_pool_pa, venc_sw_iova, venc_hw_iova;
static uint64_t venc_yuv_pa, venc_yuv_iova;
static uint32_t venc_yuv_cap, venc_yuv_nsec;
static uint32_t venc_pool_off, venc_bs_off, venc_work_cnt, venc_seq;

static struct tbvdec_dyn_work venc_dyn[TBVENC_MAX_DYN_WORK];
static uint32_t venc_dyn_cnt;
static uint64_t venc_dyn_sw_cur, venc_dyn_hw_cur;

static int venc_dev_opened;
static int venc_cmd_done, venc_cmd_status;
static uint32_t venc_cmd_rx_id, venc_ack_bs_size, venc_ack_is_key, venc_ack_state;
static uint32_t venc_put_done, venc_put_bs_size, venc_put_is_key, venc_put_flags;
static uint32_t venc_codec_target = TBVENC_CODEC_H264;
static uint32_t venc_codec_fourcc = TBVENC_FOURCC_H264;
static uint64_t venc_inst_addr;
static struct tbvenc_vsi *venc_vsi;
static uint32_t venc_pic_w, venc_pic_h, venc_buf_w, venc_buf_h;
static uint8_t  venc_hdr_buf[4096];
static uint32_t venc_hdr_len;
static uint32_t venc_sv_cfg12;
static int venc_probe_state;

static uint32_t
tbvenc_codec_to_fourcc(uint32_t codec_id)
{
    switch (codec_id) {
    case TBVENC_CODEC_H264: return TBVENC_FOURCC_H264;
    case TBVENC_CODEC_H265: return TBVENC_FOURCC_H265;
    case TBVENC_CODEC_HEIF: return TBVENC_FOURCC_HEIF;
    default: return 0;
    }
}

static int
tbvenc_map_hw(void)
{
    if (!venc_sys)   venc_sys   = ml_io_map(TBVENC_VENCSYS_PHYS, 0x1000);
    if (!venc_sys1)  venc_sys1  = ml_io_map(TBVENC_VENCSYS1_PHYS, 0x1000);
    if (!venc_larb7) venc_larb7 = ml_io_map(TBVENC_LARB7_PHYS, 0x1000);
    if (!venc_larb8) venc_larb8 = ml_io_map(TBVENC_LARB8_PHYS, 0x1000);
    if (!venc_core0) venc_core0 = ml_io_map(TBVENC_CORE0_PHYS, 0x6000);
    if (!venc_core1) venc_core1 = ml_io_map(TBVENC_CORE1_PHYS, 0x6000);
    if (!venc_spm)     venc_spm     = ml_io_map(TBVENC_SPM_PHYS, 0x1000);
    if (!venc_infra)   venc_infra   = ml_io_map(TBVENC_INFRA_PHYS, 0x1000);
    if (!venc_mminfra) venc_mminfra = ml_io_map(TBVENC_MMINFRA_PHYS, 0x1000);
    if (!venc_sys || !venc_sys1 || !venc_larb7 || !venc_larb8 ||
        !venc_core0 || !venc_core1 || !venc_spm || !venc_infra || !venc_mminfra)
        return ENOMEM;
    return 0;
}

static int
tbvenc_spm_pd(uint32_t off, int on, const char *name)
{
    uint32_t v = vcp_rd32(venc_spm, off);
    if (on) {
        if ((v & 0xc0000000u) == 0xc0000000u) return 0;
        v |= (1u << 2); vcp_wr32(venc_spm, off, v);
        v |= (1u << 3); vcp_wr32(venc_spm, off, v);
        for (unsigned t = 0; t < 2000; t++) {
            if ((vcp_rd32(venc_spm, off) & 0xc0000000u) == 0xc0000000u) break;
            delay(5);
        }
        v = vcp_rd32(venc_spm, off);
        v |= (1u << 4);  vcp_wr32(venc_spm, off, v);
        v &= ~(1u << 1); vcp_wr32(venc_spm, off, v);
        v &= ~(1u << 4); vcp_wr32(venc_spm, off, v);
        v |= (1u << 0);  vcp_wr32(venc_spm, off, v);
        v &= ~(1u << 8); vcp_wr32(venc_spm, off, v);
        for (unsigned t = 0; t < 2000; t++) {
            if (!(vcp_rd32(venc_spm, off) & (1u << 12))) return 0;
            delay(5);
        }
        printf("tb375fc-venc: spm %s ON sram timeout ctl=0x%x\n", name, vcp_rd32(venc_spm, off));
        return ETIMEDOUT;
    } else {
        if ((v & 0xc0000000u) == 0u) return 0;
        v |= (1u << 8); vcp_wr32(venc_spm, off, v);
        for (unsigned t = 0; t < 2000; t++) {
            if (vcp_rd32(venc_spm, off) & (1u << 12)) break;
            delay(5);
        }
        v = vcp_rd32(venc_spm, off);
        v |= (1u << 1);  vcp_wr32(venc_spm, off, v);
        v |= (1u << 4);  vcp_wr32(venc_spm, off, v);
        v &= ~(1u << 0); vcp_wr32(venc_spm, off, v);
        v &= ~(1u << 3); vcp_wr32(venc_spm, off, v);
        v &= ~(1u << 2); vcp_wr32(venc_spm, off, v);
        for (unsigned t = 0; t < 2000; t++) {
            if ((vcp_rd32(venc_spm, off) & 0xc0000000u) == 0u) return 0;
            delay(5);
        }
        printf("tb375fc-venc: spm %s OFF timeout ctl=0x%x\n", name, vcp_rd32(venc_spm, off));
        return ETIMEDOUT;
    }
}

static void
tbvenc_bp(uint32_t reg, uint32_t sta, uint32_t mask, int set)
{
    vcp_wr32(venc_infra, reg, mask);
    for (unsigned t = 0; t < 1000; t++) {
        uint32_t s = vcp_rd32(venc_infra, sta);
        if (set ? ((s & mask) == mask) : ((s & mask) == 0)) return;
        delay(5);
    }
}

static int
tbvenc_clk_vote(int on)
{
    if (on) {
        vcp_wr32(vcp_hwv, TBVENC_HWV_CG22_SET, TBVENC_MUX_PDN_BIT);
        for (unsigned t = 0; t < 20000; t++) {
            if ((vcp_rd32(vcp_hwv, TBVENC_HWV_CG22_SET) & TBVENC_MUX_PDN_BIT) &&
                (vcp_rd32(vcp_hwv, TBVENC_HWV_CG22_DONE) & TBVENC_MUX_PDN_BIT) &&
                !(vcp_rd32(vcp_topck, TBVENC_CLK_CFG_12) & TBVENC_MUX_PDN_BIT))
                return 0;
            delay(5);
        }
        return ETIMEDOUT;
    } else {
        vcp_wr32(vcp_hwv, TBVENC_HWV_CG22_CLR, TBVENC_MUX_PDN_BIT);
        for (unsigned t = 0; t < 20000; t++) {
            if (!(vcp_rd32(vcp_hwv, TBVENC_HWV_CG22_SET) & TBVENC_MUX_PDN_BIT) &&
                (vcp_rd32(vcp_hwv, TBVENC_HWV_CG22_DONE) & TBVENC_MUX_PDN_BIT))
                return 0;
            delay(5);
        }
        return ETIMEDOUT;
    }
}

/* MT6897 SMI LARB7/8 OSTDL BWL table (lenovo-mt8792-modules/drivers/memory/mtk-smi.c) */
static const uint8_t tbvenc_larb78_bwl[32] = {
    0x20, 0x04, 0x07, 0x01, 0x01, 0x1b, 0x1b, 0x07,
    0x04, 0x01, 0x01, 0x08, 0x08, 0x08, 0x03, 0x08,
    0x03, 0x03, 0x05, 0x0d, 0x0d, 0x04, 0x02, 0x08,
    0x0b, 0x03, 0x04, 0x08, 0x05, 0x01, 0x01, 0x07,
};

static void
tbvenc_setup_larb(vm_offset_t larb, uint32_t int_thrt)
{
    for (unsigned p = 0; p < 32u; p++) {
        vcp_wr32(larb, 0x380u + p * 4u, (vcp_rd32(larb, 0x380u + p * 4u) & ~0xf01u) | 1u);
        vcp_wr32(larb, 0x200u + p * 4u, tbvenc_larb78_bwl[p]);
    }
    vcp_wr32(larb, 0x024u, 0x370223u); /* SMI_LARB_CMD_THRT_CON */
    vcp_wr32(larb, 0x524u, int_thrt);  /* INT_SMI_LARB_CMD_THRT_CON */
    vcp_wr32(larb, 0x040u, 0x1u);      /* SMI_LARB_SW_FLAG */
    vcp_wr32(larb, 0x070u, 0xffffffffu); /* SMI_LARB_DISABLE_ULTRA */
}

static int
tbvenc_hw_power_on(void)
{
    if (venc_powered) return 0;
    int err = tbvenc_map_hw();
    if (err) return err;

    /* Select mainpll_d4 (546 MHz, within 0.725V Vcore opp-3) and vote CLK_TOP_VENC via HWV CG22 */
    venc_sv_cfg12 = vcp_rd32(vcp_topck, TBVENC_CLK_CFG_12);
    vcp_wr32(vcp_topck, TBVENC_CLK_CFG_12 + 8u, TBVENC_MUX_MASK);
    vcp_wr32(vcp_topck, TBVENC_CLK_CFG_12 + 4u, TBVENC_MUX_MAINPLL_D4);
    vcp_wr32(vcp_topck, TBVCP_CLK_CFG_UPD1, TBVENC_MUX_UPD_BIT);
    delay(20);
    err = tbvenc_clk_vote(1);
    if (err) {
        printf("tb375fc-venc: HWV CG22 vote ON failed cfg12=0x%x done=0x%x\n",
            vcp_rd32(vcp_topck, TBVENC_CLK_CFG_12), vcp_rd32(vcp_hwv, TBVENC_HWV_CG22_DONE));
        return err;
    }

    /* Power on VEN0 (0xe5c) -> ungate vencsys -> release MMSYS0/1 bus prot (reverse order) -> LARB7 */
    err = tbvenc_spm_pd(TBVENC_SPM_VEN0_OFF, 1, "ven0");
    if (err) { (void)tbvenc_clk_vote(0); return err; }
    vcp_wr32(venc_sys, 0x004u, TBVENC_CG_MASK); /* set_ofs=0x4 enables inverted gates */
    tbvenc_bp(0x208u, 0x20cu, (1u << 15), 0);   /* MMSYS1_VEN0_2ND */
    tbvenc_bp(0x1e8u, 0x1ecu, (1u << 13), 0);   /* MMSYS0_VEN0_2ND */
    tbvenc_bp(0x208u, 0x20cu, (1u << 14), 0);   /* MMSYS1_VEN0 */
    tbvenc_bp(0x1e8u, 0x1ecu, (1u << 12), 0);   /* MMSYS0_VEN0 */
    tbvenc_setup_larb(venc_larb7, 0x370256u);

    /* Power on VEN1 (0xe60) -> ungate vencsys_c1 -> release MMSYS0/1 bus prot (reverse order) -> LARB8 */
    err = tbvenc_spm_pd(TBVENC_SPM_VEN1_OFF, 1, "ven1");
    if (!err) {
        vcp_wr32(venc_sys1, 0x004u, TBVENC_CG_MASK);
        tbvenc_bp(0x208u, 0x20cu, (1u << 17), 0); /* MMSYS1_VEN1_2ND */
        tbvenc_bp(0x1e8u, 0x1ecu, (1u << 23), 0); /* MMSYS0_VEN1_2ND */
        tbvenc_bp(0x208u, 0x20cu, (1u << 16), 0); /* MMSYS1_VEN1 */
        tbvenc_bp(0x1e8u, 0x1ecu, (1u << 22), 0); /* MMSYS0_VEN1 */
        tbvenc_setup_larb(venc_larb8, 0x370223u);
    }

    venc_powered = 1;
    printf("tb375fc-venc: HW ON cfg12=0x%x cg=0x%x/0x%x c0=0x%x c1=0x%x\n",
        vcp_rd32(vcp_topck, TBVENC_CLK_CFG_12),
        vcp_rd32(venc_sys, 0x000u), vcp_rd32(venc_sys1, 0x000u),
        vcp_rd32(venc_core0, 0x000u), vcp_rd32(venc_core1, 0x000u));
    return 0;
}

static void
tbvenc_hw_power_off(void)
{
    if (!venc_powered) return;
    /* VEN1 power-off: assert bus prot forward order (1ST -> 2ND), gate clks, SPM off */
    for (unsigned p = 0; p < 32u; p++)
        vcp_wr32(venc_larb8, 0x380u + p * 4u, 0u);
    tbvenc_bp(0x1e4u, 0x1ecu, (1u << 22), 1);
    tbvenc_bp(0x204u, 0x20cu, (1u << 16), 1);
    tbvenc_bp(0x1e4u, 0x1ecu, (1u << 23), 1);
    tbvenc_bp(0x204u, 0x20cu, (1u << 17), 1);
    vcp_wr32(venc_sys1, 0x008u, TBVENC_CG_MASK);
    (void)tbvenc_spm_pd(TBVENC_SPM_VEN1_OFF, 0, "ven1");

    /* VEN0 power-off: assert bus prot forward order (1ST -> 2ND), gate clks, SPM off */
    for (unsigned p = 0; p < 32u; p++)
        vcp_wr32(venc_larb7, 0x380u + p * 4u, 0u);
    tbvenc_bp(0x1e4u, 0x1ecu, (1u << 12), 1);
    tbvenc_bp(0x204u, 0x20cu, (1u << 14), 1);
    tbvenc_bp(0x1e4u, 0x1ecu, (1u << 13), 1);
    tbvenc_bp(0x204u, 0x20cu, (1u << 15), 1);
    vcp_wr32(venc_sys, 0x008u, TBVENC_CG_MASK);
    (void)tbvenc_spm_pd(TBVENC_SPM_VEN0_OFF, 0, "ven0");

    /* Restore CLK_CFG_12 mux and release HWV CG22 vote (never touch MMINFRA_SMI!) */
    vcp_wr32(vcp_topck, TBVENC_CLK_CFG_12 + 8u, TBVENC_MUX_MASK);
    vcp_wr32(vcp_topck, TBVENC_CLK_CFG_12 + 4u, venc_sv_cfg12 & TBVENC_MUX_MASK);
    vcp_wr32(vcp_topck, TBVCP_CLK_CFG_UPD1, TBVENC_MUX_UPD_BIT);
    (void)tbvenc_clk_vote(0);
    venc_powered = 0;
}

static int
tbvenc_ensure_pool(void)
{
    if (!venc_pool_kva) {
        if (kmem_alloc_contig(kernel_map, &venc_pool_kva, TBVENC_POOL_SIZE, PAGE_MASK, 0, 0,
                KMA_KOBJECT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS)
            return ENOMEM;
        venc_pool_pa = kvtophys(venc_pool_kva);
        memset((void *)venc_pool_kva, 0, TBVENC_POOL_SIZE);
        cam_cache_civac(venc_pool_kva, TBVENC_POOL_SIZE);
        unsigned nsec = (TBVENC_POOL_SIZE >> 20) + 1u;
        int e1 = tbcam_miommu_map_sections(TBVENC_SW_IOVA_BASE, venc_pool_pa, nsec);
        int e2 = tbcam_miommu_map_sections(TBVENC_HW_IOVA_BASE, venc_pool_pa, nsec);
        if (e1 || e2) return e1 ? e1 : e2;
        venc_sw_iova = TBVENC_SW_IOVA_BASE + (venc_pool_pa & 0xfffffULL);
        venc_hw_iova = TBVENC_HW_IOVA_BASE + (venc_pool_pa & 0xfffffULL);
        printf("tb375fc-venc: pool pa=0x%llx sw=0x%llx hw=0x%llx size=0x%x\n",
            (unsigned long long)venc_pool_pa, (unsigned long long)venc_sw_iova,
            (unsigned long long)venc_hw_iova, TBVENC_POOL_SIZE);
    }
    tbvdec_setup_disp_iommu();
    tbvdec_diommu_flush();
    return 0;
}

static uint32_t
tbvenc_pool_alloc(uint32_t len, uint32_t pad)
{
    if (!venc_pool_kva) return 0xffffffffu;
    uint32_t sz = (len + pad + 4095u) & ~4095u;
    if (venc_pool_off + sz > TBVENC_POOL_SIZE) return 0xffffffffu;
    uint32_t off = venc_pool_off;
    venc_pool_off += sz;
    memset((void *)(venc_pool_kva + off), 0, sz);
    cam_cache_civac(venc_pool_kva + off, sz);
    return off;
}

static void
tbvenc_free_dyn(void)
{
    for (uint32_t i = 0; i < venc_dyn_cnt; i++) {
        if (venc_dyn[i].kva) {
            tbvdec_unmap_range(venc_dyn[i].slot_iova, venc_dyn[i].nsec);
            kmem_free(kernel_map, venc_dyn[i].kva, venc_dyn[i].size);
            venc_dyn[i].kva = 0;
        }
    }
    venc_dyn_cnt = 0;
    venc_dyn_sw_cur = TBVENC_DYN_SW_BASE;
    venc_dyn_hw_cur = TBVENC_DYN_HW_BASE;
    if (venc_yuv_kva) {
        tbvdec_unmap_range(TBVENC_YUV_IOVA_BASE, venc_yuv_nsec);
        kmem_free(kernel_map, venc_yuv_kva, venc_yuv_cap);
        venc_yuv_kva = 0;
        venc_yuv_pa = 0;
        venc_yuv_iova = 0;
        venc_yuv_cap = 0;
        venc_yuv_nsec = 0;
    }
    if (cam_iommu_ready && cam_miommu) {
        cam_wr32(cam_miommu, 0x02c, 3u);
        cam_wr32(cam_miommu, 0x020, 2u);
    }
    tbvdec_diommu_flush();
}

static int
tbvenc_alloc_yuv(uint32_t sz)
{
    sz = (sz + 4095u) & ~4095u;
    if (sz > 30u * 1024u * 1024u) return EINVAL;
    if (venc_yuv_kva && venc_yuv_cap >= sz) return 0;
    if (venc_yuv_kva) {
        tbvdec_unmap_range(TBVENC_YUV_IOVA_BASE, venc_yuv_nsec);
        kmem_free(kernel_map, venc_yuv_kva, venc_yuv_cap);
        venc_yuv_kva = 0;
    }
    if (kmem_alloc_contig(kernel_map, &venc_yuv_kva, sz, PAGE_MASK, 0, 0,
            KMA_KOBJECT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS)
        return ENOMEM;
    venc_yuv_pa = kvtophys(venc_yuv_kva);
    venc_yuv_cap = sz;
    memset((void *)venc_yuv_kva, 0, sz);
    cam_cache_civac(venc_yuv_kva, sz);
    venc_yuv_nsec = (sz + (uint32_t)(venc_yuv_pa & 0xfffffULL) + 0xfffffu) >> 20;
    if (tbcam_miommu_map_sections(TBVENC_YUV_IOVA_BASE, venc_yuv_pa, venc_yuv_nsec)) {
        kmem_free(kernel_map, venc_yuv_kva, sz);
        venc_yuv_kva = 0;
        return EIO;
    }
    tbvdec_diommu_flush();
    venc_yuv_iova = TBVENC_YUV_IOVA_BASE + (venc_yuv_pa & 0xfffffULL);
    return 0;
}

static int
tbvenc_alloc_work(uint32_t type, uint32_t len, uint64_t *out_iova)
{
    uint32_t pad = (type == TBVDEC_MEM_SW) ? 256u : 0u;
    uint32_t sz = (len + pad + 4095u) & ~4095u;
    if (sz <= 256u * 1024u) {
        uint32_t off = tbvenc_pool_alloc(len, pad);
        if (off != 0xffffffffu) {
            *out_iova = ((type == TBVDEC_MEM_SW) ? venc_sw_iova : venc_hw_iova) + off;
            return 0;
        }
    }
    if (venc_dyn_cnt >= TBVENC_MAX_DYN_WORK) return ENOSPC;
    vm_offset_t kva = 0;
    if (kmem_alloc_contig(kernel_map, &kva, sz, PAGE_MASK, 0, 0,
            KMA_KOBJECT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS)
        return ENOMEM;
    uint64_t pa = kvtophys(kva);
    memset((void *)kva, 0, sz);
    cam_cache_civac(kva, sz);
    uint32_t nsec = (sz + (uint32_t)(pa & 0xfffffULL) + 0xfffffu) >> 20;
    uint64_t *cur = (type == TBVDEC_MEM_SW) ? &venc_dyn_sw_cur : &venc_dyn_hw_cur;
    uint64_t lim  = (type == TBVDEC_MEM_SW) ? TBVENC_DYN_SW_LIMIT : TBVENC_DYN_HW_LIMIT;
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
    venc_dyn[venc_dyn_cnt++] = (struct tbvdec_dyn_work){ kva, sz, nsec, slot_iova };
    *out_iova = slot_iova + (pa & 0xfffffULL);
    return 0;
}

static void
tbvenc_collect_free_ring(void)
{
    if (!venc_vsi) return;
    cam_cache_civac((vm_offset_t)venc_vsi, sizeof(*venc_vsi));
    struct tbvenc_ring_free *r = &venc_vsi->list_free;
    if (r->read_idx >= 0 && r->read_idx < 64 && r->write_idx >= 0 && r->write_idx < 64) {
        int32_t cnt = r->count;
        if (cnt < 0 || cnt > 64) {
            cnt = (r->write_idx >= r->read_idx) ? (r->write_idx - r->read_idx)
                                                : (r->write_idx + 64 - r->read_idx);
        }
        while (cnt > 0) {
            uint32_t idx = (uint32_t)r->read_idx;
            venc_put_bs_size = r->bs_size[idx];
            venc_put_is_key  = r->is_key_frm[idx];
            venc_put_flags   = r->flags[idx];
            venc_put_done++;
            r->read_idx = (r->read_idx == 63) ? 0 : (r->read_idx + 1);
            r->count--;
            cnt--;
        }
        cam_cache_civac((vm_offset_t)&venc_vsi->list_free, sizeof(venc_vsi->list_free));
    }
}

static void
tbvenc_dump_vcp_log(const char *tag)
{
    if (!vcp_shm_kva) return;
    vm_offset_t log_base = vcp_shm_kva + TBVCP_OFF_LOGGER;
    cam_cache_civac(log_base, 64u);
    uint32_t r_pos = *(volatile uint32_t *)(log_base + TBVCP_LOG_INFO_OFF);
    uint32_t w_pos = *(volatile uint32_t *)(log_base + TBVCP_LOG_INFO_OFF + 4u);
    printf("tb375fc-venc: VCP log[%s] r=%u w=%u\n", tag, r_pos, w_pos);
    if (w_pos == 0 || w_pos > TBVCP_LOG_BUF_SIZE) return;
    uint32_t len = (w_pos > 1536u) ? 1536u : w_pos;
    uint32_t off = w_pos - len;
    cam_cache_civac(log_base + TBVCP_LOG_BUF_OFF + off, len + 64u);
    char tmp[1540];
    memcpy(tmp, (const void *)(log_base + TBVCP_LOG_BUF_OFF + off), len);
    for (uint32_t i = 0; i < len; i++) {
        if (tmp[i] == 0) tmp[i] = ' ';
    }
    tmp[len] = 0;
    for (uint32_t p = 0; p < len; p += 240u) {
        char chunk[248];
        uint32_t clen = (len - p > 240u) ? 240u : (len - p);
        memcpy(chunk, tmp + p, clen);
        chunk[clen] = 0;
        printf("%s", chunk);
    }
    printf("\n");
    IOSleep(20);
}

static void
tbvenc_handle_rx(const uint32_t *words, unsigned nwords)
{
    struct tbvdec_share_obj obj;
    memset(&obj, 0, sizeof(obj));
    unsigned copy_bytes = nwords * 4u;
    if (copy_bytes > sizeof(obj)) copy_bytes = sizeof(obj);
    memcpy(&obj, words, copy_bytes);

    uint8_t buf[64];
    memcpy(buf, obj.share_buf, sizeof(buf));
    struct tbvenc_msg_prefix *p = (struct tbvenc_msg_prefix *)buf;
    uint32_t id = p->msg_id;
    uint32_t sz = obj.len < 64u ? obj.len : 64u;

    /* VCU -> AP ACKs (0x2000..0x2006) */
    if ((id & 0xf000u) == 0x2000u) {
        if (id == TBVENC_VCU_TRACE) {
            if (venc_trace_cnt < 6u) {
                venc_trace_cnt++;
                printf("tb375fc-venc: RX TRACE #%u st=%d\n", venc_trace_cnt, p->status);
            }
            return;
        }
        if (id == TBVENC_VCU_INIT_DONE) {
            struct tbvenc_init_ack *ia = (struct tbvenc_init_ack *)buf;
            venc_inst_addr = ia->vcu_inst_addr;
        }
        /* Note: in VCP mode VCU_IPIMSG_ENC_ENCODE_DONE is a 24B prefix-only ACK;
         * actual bs_size & is_key_frm arrive in vsi->list_free + PUT_BUFFER. */
        venc_cmd_rx_id  = id;
        venc_cmd_status = p->status;
        venc_cmd_done   = 1;
        return;
    }

    /* VCU -> AP requests (0x3000..0x3009): handle and reply with id + 0x1000 */
    int32_t ret = 0;
    if (id == TBVENC_VCU_MEM_ALLOC) {
        struct tbvenc_mem_op *op = (struct tbvenc_mem_op *)buf;
        if (op->mem.type == TBVDEC_MEM_SHM) {
            op->mem.va   = TBVENC_INST_TAG;
            op->mem.pa   = vcp_shm_iova + TBVCP_OFF_VENC;
            op->mem.iova = vcp_shm_iova + TBVCP_OFF_VENC;
            op->mem.len  = TBVCP_SZ_VENC;
            op->vcp_addr[0] = vcp_pack_iova(vcp_shm_iova + TBVCP_OFF_VENC_PROP);
            op->vcp_addr[1] = vcp_pack_iova(vcp_shm_iova + TBVCP_OFF_VENC_LOG);
            sz = sizeof(struct tbvenc_mem_op);
        } else if (op->mem.type <= TBVDEC_MEM_UBE_HW && op->mem.len > 0) {
            uint64_t iova = 0;
            int aerr = tbvenc_alloc_work(op->mem.type, op->mem.len, &iova);
            if (aerr) {
                printf("tb375fc-venc: work alloc fail err=%d type=%u len=0x%x dyn=%u\n",
                    aerr, op->mem.type, op->mem.len, venc_dyn_cnt);
                op->mem.pa = 0; op->mem.iova = 0; ret = -1;
            } else {
                op->mem.va   = TBVENC_WORK_TAG + (++venc_work_cnt);
                op->mem.pa   = iova;
                op->mem.iova = iova;
            }
            sz = sizeof(struct tbvenc_mem_op);
        } else {
            printf("tb375fc-venc: RX MEM_ALLOC unsupported type=%u len=0x%x\n", op->mem.type, op->mem.len);
            op->mem.pa = 0; op->mem.iova = 0; ret = -1;
            sz = sizeof(struct tbvenc_mem_op);
        }
    } else if (id == TBVENC_VCU_MEM_FREE) {
        ret = 0;
        sz = sizeof(struct tbvenc_mem_op);
    } else if (id == TBVENC_VCU_CHECK_CODEC) {
        struct tbvenc_common_msg *cm = (struct tbvenc_common_msg *)buf;
        ret = ((uint32_t)cm->codec_id == venc_codec_target) ? 0 : -1;
    } else if (id == TBVENC_VCU_PUT_BUFFER) {
        tbvenc_collect_free_ring();
        ret = 0;
    } else if (id == TBVENC_VCU_WAIT_ISR) {
        struct tbvenc_waitisr_msg *wi = (struct tbvenc_waitisr_msg *)buf;
        vm_offset_t core = (p->status == 1) ? venc_core1 : venc_core0;
        uint32_t ist = 0;
        for (unsigned t = 0; t < 100000; t++) {
            ist = vcp_rd32(core, TBVENC_IRQ_STATUS_OFF);
            if (ist) break;
            delay(10);
        }
        if (ist) {
            vcp_wr32(core, TBVENC_IRQ_ACK_OFF, ist);
            wi->irq_status = ist;
            wi->timeout = 0;
        } else {
            wi->irq_status = 0;
            wi->timeout = 1;
            printf("tb375fc-venc: WAIT_ISR timeout core=%d\n", p->status);
        }
        ret = 0;
        sz = sizeof(struct tbvenc_waitisr_msg);
    } else if (id == TBVENC_VCU_POWER_ON || id == TBVENC_VCU_POWER_OFF ||
               id == TBVENC_VCU_SMI_DUMP || id == TBVENC_VCU_FRAME_DUMP) {
        if (id == TBVENC_VCU_SMI_DUMP)
            printf("tb375fc-venc: RX SMI_DUMP status=%d\n", p->status);
        ret = 0;
    } else {
        printf("tb375fc-venc: RX unknown req msg=0x%x status=%d\n", id, p->status);
        return;
    }

    p->msg_id = id + 0x1000u;
    p->ctx_id = 1u;
    p->status = ret;
    struct tbvdec_share_obj rep;
    memset(&rep, 0, sizeof(rep));
    rep.id  = obj.id;
    rep.len = sz;
    memcpy(rep.share_buf, buf, sz);
    unsigned rep_bytes = (8u + sz + 3u) & ~3u;
    (void)tbvcp_ipi_send(TBVCP_IPI_OUT_VENC_0, &rep, rep_bytes);
}

static int
tbvenc_send_cmd(const void *msg, unsigned len, uint32_t expect_ack, unsigned timeout_ms)
{
    struct tbvdec_share_obj obj;
    memset(&obj, 0, sizeof(obj));
    obj.id  = TBVENC_SRV_COMMON;
    obj.len = len;
    memcpy(obj.share_buf, msg, len);
    venc_cmd_done   = 0;
    venc_cmd_status = -1;
    venc_cmd_rx_id  = 0;
    unsigned total = (8u + len + 3u) & ~3u;
    int err = tbvcp_ipi_send(TBVCP_IPI_OUT_VENC_0, &obj, total);
    if (err) return err;

    /* Busy-poll first 500 us for low-latency replies, then 1 ms sleep */
    for (unsigned us = 0; us < 500; us += 10) {
        tbvcp_poll_mailboxes();
        if (venc_cmd_done) {
            if (venc_cmd_rx_id != expect_ack || venc_cmd_status != 0) return EIO;
            return 0;
        }
        delay(10);
    }
    for (unsigned ms = 0; ms < timeout_ms; ms++) {
        tbvcp_poll_mailboxes();
        if (venc_cmd_done) {
            if (venc_cmd_rx_id != expect_ack || venc_cmd_status != 0) return EIO;
            return 0;
        }
        IOSleep(1);
    }
    return ETIMEDOUT;
}

static void
tbvenc_session_close_locked(void)
{
    if (!venc_sess_open && !venc_powered) return;
    if (venc_inst_addr && vcp_running) {
        /* Flush any pending async frames */
        if (venc_vsi) {
            venc_vsi->venc.venc_bs_va = 0;
            venc_vsi->venc.venc_fb_va = 0;
            cam_cache_civac((vm_offset_t)venc_vsi, sizeof(*venc_vsi));
            struct tbvenc_ap_enc fin;
            memset(&fin, 0, sizeof(fin));
            fin.msg_id = TBVENC_AP_ENCODE;
            fin.ctx_id = 1u;
            fin.vcu_inst_addr = venc_inst_addr;
            fin.bs_mode = TBVENC_BS_MODE_FRAME_FINAL;
            (void)tbvenc_send_cmd(&fin, sizeof(fin), TBVENC_VCU_ENCODE_DONE, 1000);
        }
        struct tbvenc_ap_deinit deinit = { TBVENC_AP_DEINIT, 1u, venc_inst_addr, 0u };
        (void)tbvenc_send_cmd(&deinit, sizeof(deinit), TBVENC_VCU_DEINIT_DONE, 1000);
        for (unsigned ms = 0; ms < 10; ms++) {
            tbvcp_poll_mailboxes();
            IOSleep(1);
        }
    }
    venc_inst_addr = 0;
    venc_vsi = NULL;
    venc_sess_open = 0;
    venc_hdr_len = 0;
    tbvenc_hw_power_off();
    if (!vdec_sess_open && !vdec_powered) tbvcp_stop();
    tbvenc_free_dyn();
}

static int
tbvenc_session_open_locked(struct tbvenc_open_req *req)
{
    uint32_t fcc = tbvenc_codec_to_fourcc(req->codec_id);
    if (!fcc) return EINVAL;
    if (req->width < 64 || req->height < 64 || req->width > 4352 || req->height > 3200)
        return EINVAL;
    if (venc_sess_open) return EBUSY;

    int err = tbvcp_start();
    if (err) return err;
    err = tbvenc_ensure_pool();
    if (err) { if (!vdec_sess_open) tbvcp_stop(); return err; }

    /* Ensure DVFSRC Vcore 0.775V + high DRAM OPP */
    if (!ds_map() && !(ds_rd(0x000) & 1u)) {
        (void)ds_smc(0);
        IOSleep(10);
    }

    err = tbvenc_hw_power_on();
    if (err) { if (!vdec_sess_open) tbvcp_stop(); return err; }
    (void)tbvdec_mmd_init();

    venc_pool_off   = 0;
    venc_work_cnt   = 0;
    venc_dyn_cnt    = 0;
    venc_dyn_sw_cur = TBVENC_DYN_SW_BASE;
    venc_dyn_hw_cur = TBVENC_DYN_HW_BASE;
    venc_inst_addr  = 0;
    venc_vsi        = NULL;
    venc_seq        = 0;
    venc_hdr_len    = 0;
    venc_trace_cnt  = 0;

    /* Reserve 4 MiB output bitstream buffer at front of Tier 1a pool */
    venc_bs_off = tbvenc_pool_alloc(TBVENC_BS_SLOT_SIZE, 0);
    if (venc_bs_off == 0xffffffffu) { tbvenc_session_close_locked(); return ENOMEM; }

    uint32_t buf_w = (req->width  + 15u) & ~15u;
    uint32_t buf_h = (req->height + 31u) & ~31u;
    uint32_t y_sz  = buf_w * buf_h;
    uint32_t uv_sz = y_sz / 2u;
    err = tbvenc_alloc_yuv(y_sz + uv_sz);
    if (err) { tbvenc_session_close_locked(); return err; }

    if (!venc_shm_inited) {
        memset((void *)(vcp_shm_kva + TBVCP_OFF_VENC_PROP), 0, 0x400u);
        memset((void *)(vcp_shm_kva + TBVCP_OFF_VENC_LOG), 0, 0x400u);
        memset((void *)(vcp_shm_kva + TBVCP_OFF_VENC), 0, TBVCP_SZ_VENC);
        cam_cache_civac(vcp_shm_kva + TBVCP_OFF_VENC_PROP, 0x400u);
        cam_cache_civac(vcp_shm_kva + TBVCP_OFF_VENC_LOG, 0x400u);
        cam_cache_civac(vcp_shm_kva + TBVCP_OFF_VENC, TBVCP_SZ_VENC);
        venc_shm_inited = 1;
    }

    venc_codec_target = req->codec_id;
    venc_codec_fourcc = fcc;
    venc_pic_w = req->width;
    venc_pic_h = req->height;
    venc_buf_w = buf_w;
    venc_buf_h = buf_h;

    /* 1. AP_IPIMSG_ENC_INIT (VCP will callback SHM MEM_ALLOC + CHECK_CODEC_ID) */
    struct tbvenc_msg_prefix init = { TBVENC_AP_INIT, 1u, TBVENC_INST_TAG, 0, 0 };
    err = tbvenc_send_cmd(&init, sizeof(init), TBVENC_VCU_INIT_DONE, 3000);
    if (err || !venc_inst_addr) {
        printf("tb375fc-venc: codec=%u ENC_INIT fail err=%d rx=0x%x st=%d inst=0x%llx\n",
            req->codec_id, err, venc_cmd_rx_id, venc_cmd_status, (unsigned long long)venc_inst_addr);
        tbvenc_dump_vcp_log("INIT_FAIL");
        tbvenc_session_close_locked();
        return err ? err : EIO;
    }

    uint64_t vsi_off = (venc_inst_addr & 0x0fffffffULL) - ((vcp_shm_iova + TBVCP_OFF_VENC) & 0x0fffffffULL);
    if (vsi_off > TBVCP_SZ_VENC - sizeof(struct tbvenc_vsi)) {
        printf("tb375fc-venc: bad vsi_off=0x%llx\n", (unsigned long long)vsi_off);
        tbvenc_session_close_locked();
        return ERANGE;
    }
    venc_vsi = (struct tbvenc_vsi *)(vcp_shm_kva + TBVCP_OFF_VENC + vsi_off);
    cam_cache_civac((vm_offset_t)venc_vsi, sizeof(*venc_vsi));

    /* 2. Populate venc_vsi->config and send VENC_SET_PARAM_ENC */
    uint32_t fps = req->fps ? req->fps : 30u;
    uint32_t gop = req->gop_size ? req->gop_size : 30u;
    uint32_t bps = req->bitrate;
    if (!bps) {
        uint64_t px = (uint64_t)req->width * req->height;
        bps = (px >= 3840ULL * 2160ULL) ? 20000000u :
              (px >= 1920ULL * 1080ULL) ? 8000000u : 2500000u;
    }

    struct tbvenc_config *c = &venc_vsi->config;
    memset(c, 0, sizeof(*c));
    c->input_fourcc  = TBVENC_YUV_NV12;
    c->bitrate       = bps;
    c->pic_w         = req->width;
    c->pic_h         = req->height;
    c->buf_w         = buf_w;
    c->buf_h         = buf_h;
    c->gop_size      = gop;
    c->intra_period  = gop;
    c->framerate     = fps;
    c->operationrate = fps;
    c->prependheader = (req->flags & 2u) ? 0u : 1u; /* default: prepend SPS/PPS/VPS to IDR */
    c->bitratemode   = 0u; /* VBR */
    c->max_w         = buf_w;
    c->max_h         = buf_h;
    c->ctx_id        = 1u;
    c->priority      = -1;
    c->codec_fmt     = fcc;
    c->max_qp        = 51u;
    c->min_qp        = 18u;
    c->color_desc.color_primaries     = 1u; /* BT.709 */
    c->color_desc.transform_character = 1u;
    c->color_desc.matrix_coeffs       = 1u;
    if (req->codec_id == TBVENC_CODEC_H264) {
        c->profile = req->profile ? req->profile : 4u; /* V4L2 H264 HIGH = 4 */
        c->level   = req->level   ? req->level   : ((buf_w > 1920u) ? 15u : 12u); /* 5.1=15, 4.1=12 */
    } else {
        c->profile = req->profile ? req->profile : 1u; /* HEVC MAIN = 1 */
        c->level   = req->level   ? req->level   : ((buf_w > 1920u) ? 25u : 20u); /* 5.1=25, 4.1=20 */
    }
    cam_cache_civac((vm_offset_t)venc_vsi, sizeof(*venc_vsi));

    struct tbvenc_ap_set_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.msg_id        = TBVENC_AP_SET_PARAM;
    sp.ctx_id        = 1u;
    sp.vcu_inst_addr = venc_inst_addr;
    sp.param_id      = TBVENC_SET_PARAM_ENC;
    sp.data_item     = 0;
    err = tbvenc_send_cmd(&sp, sizeof(sp), TBVENC_VCU_PARAM_DONE, 5000);
    if (err) {
        printf("tb375fc-venc: SET_PARAM_ENC fail err=%d rx=0x%x st=%d\n",
            err, venc_cmd_rx_id, venc_cmd_status);
        tbvenc_dump_vcp_log("SETPARAM_FAIL");
        tbvenc_session_close_locked();
        return err;
    }
    cam_cache_civac((vm_offset_t)venc_vsi, sizeof(*venc_vsi));

    /* 3. Encode sequence header (SPS/PPS/VPS) */
    vm_offset_t bs_kva  = venc_pool_kva + venc_bs_off;
    uint64_t    bs_iova = venc_sw_iova + venc_bs_off;
    memset((void *)bs_kva, 0, 4096u);
    cam_cache_civac(bs_kva, 4096u);

    venc_put_done = 0; venc_put_bs_size = 0;
    venc_ack_bs_size = 0; venc_ack_is_key = 0;
    venc_vsi->venc.venc_bs_va = TBVENC_BS_TAG + (++venc_seq);
    venc_vsi->venc.venc_fb_va = 0;
    venc_vsi->venc.bs_addr    = bs_iova;
    venc_vsi->venc.bs_dma     = bs_iova;
    venc_vsi->general_buf_fd  = -1;
    venc_vsi->general_buf_size = 0;
    cam_cache_civac((vm_offset_t)venc_vsi, sizeof(*venc_vsi));

    struct tbvenc_ap_enc hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.msg_id        = TBVENC_AP_ENCODE;
    hdr.ctx_id        = 1u;
    hdr.vcu_inst_addr = venc_inst_addr;
    hdr.bs_size       = TBVENC_BS_SLOT_SIZE;
    hdr.bs_mode       = TBVENC_BS_MODE_SEQ_HDR;
    err = tbvenc_send_cmd(&hdr, sizeof(hdr), TBVENC_VCU_ENCODE_DONE, 3000);
    if (!err) {
        tbvenc_collect_free_ring();
        for (unsigned ms = 0; ms < 1000 && !venc_put_done; ms++) {
            tbvcp_poll_mailboxes();
            tbvenc_collect_free_ring();
            if (venc_put_done) break;
            IOSleep(1);
        }
        uint32_t hlen = venc_put_done ? venc_put_bs_size : 0u;
        if (hlen > sizeof(venc_hdr_buf)) hlen = sizeof(venc_hdr_buf);
        if (hlen > 0) {
            cam_cache_civac(bs_kva, hlen + 64u);
            memcpy(venc_hdr_buf, (const void *)bs_kva, hlen);
            venc_hdr_len = hlen;
        }
    } else {
        printf("tb375fc-venc: SEQ_HDR non-fatal err=%d st=%d\n", err, venc_cmd_status);
        tbvenc_dump_vcp_log("SEQ_HDR_ERR");
    }

    venc_sess_open = 1;
    req->buf_w   = buf_w;
    req->buf_h   = buf_h;
    req->hdr_len = venc_hdr_len;
    printf("tb375fc-venc: OPEN codec=%u (%c%c%c%c) %ux%u (buf %ux%u) bps=%u fps=%u sync=%u sysram=%u slbc=%u hdr=%u work=%u\n",
        req->codec_id, fcc & 0xff, (fcc >> 8) & 0xff, (fcc >> 16) & 0xff, (fcc >> 24) & 0xff,
        req->width, req->height, buf_w, buf_h, bps, fps,
        venc_vsi->sync_mode, venc_vsi->config.sysram_enable, venc_vsi->config.slbc_ready,
        venc_hdr_len, venc_work_cnt);
    return 0;
}

static int
tbvenc_encode_frame_locked(struct tbvenc_encode_req *req, int is_user,
    const uint8_t *k_y, const uint8_t *k_uv, uint8_t *k_bs)
{
    if (!venc_sess_open || !venc_vsi || !venc_yuv_kva) return ENXIO;
    uint32_t y_stride  = req->y_stride  ? req->y_stride  : venc_pic_w;
    uint32_t uv_stride = req->uv_stride ? req->uv_stride : venc_pic_w;
    uint32_t y_sz  = venc_buf_w * venc_buf_h;
    uint32_t uv_sz = y_sz / 2u;
    uint8_t *dst_y  = (uint8_t *)venc_yuv_kva;
    uint8_t *dst_uv = dst_y + y_sz;

    /* Copy NV12 input frame into contiguous IOMMU-mapped buffer (handling stride/padding) */
    if (is_user) {
        if (y_stride == venc_buf_w && venc_pic_h == venc_buf_h) {
            int e = copyin((user_addr_t)req->src_y, dst_y, y_sz);
            if (e) return e;
        } else {
            for (uint32_t r = 0; r < venc_pic_h; r++) {
                int e = copyin((user_addr_t)(req->src_y + (uint64_t)r * y_stride),
                               dst_y + r * venc_buf_w, venc_pic_w);
                if (e) return e;
                if (venc_buf_w > venc_pic_w)
                    memset(dst_y + r * venc_buf_w + venc_pic_w, 0, venc_buf_w - venc_pic_w);
            }
            if (venc_buf_h > venc_pic_h)
                memset(dst_y + venc_pic_h * venc_buf_w, 0, (venc_buf_h - venc_pic_h) * venc_buf_w);
        }
        uint32_t uv_h = venc_pic_h / 2u;
        uint32_t uv_bh = venc_buf_h / 2u;
        if (uv_stride == venc_buf_w && uv_h == uv_bh) {
            int e = copyin((user_addr_t)req->src_uv, dst_uv, uv_sz);
            if (e) return e;
        } else {
            for (uint32_t r = 0; r < uv_h; r++) {
                int e = copyin((user_addr_t)(req->src_uv + (uint64_t)r * uv_stride),
                               dst_uv + r * venc_buf_w, venc_pic_w);
                if (e) return e;
                if (venc_buf_w > venc_pic_w)
                    memset(dst_uv + r * venc_buf_w + venc_pic_w, 128, venc_buf_w - venc_pic_w);
            }
            if (uv_bh > uv_h)
                memset(dst_uv + uv_h * venc_buf_w, 128, (uv_bh - uv_h) * venc_buf_w);
        }
    } else {
        for (uint32_t r = 0; r < venc_pic_h; r++) {
            memcpy(dst_y + r * venc_buf_w, k_y + r * y_stride, venc_pic_w);
            if (venc_buf_w > venc_pic_w)
                memset(dst_y + r * venc_buf_w + venc_pic_w, 0, venc_buf_w - venc_pic_w);
        }
        if (venc_buf_h > venc_pic_h)
            memset(dst_y + venc_pic_h * venc_buf_w, 0, (venc_buf_h - venc_pic_h) * venc_buf_w);
        uint32_t uv_h = venc_pic_h / 2u;
        uint32_t uv_bh = venc_buf_h / 2u;
        for (uint32_t r = 0; r < uv_h; r++) {
            memcpy(dst_uv + r * venc_buf_w, k_uv + r * uv_stride, venc_pic_w);
            if (venc_buf_w > venc_pic_w)
                memset(dst_uv + r * venc_buf_w + venc_pic_w, 128, venc_buf_w - venc_pic_w);
        }
        if (uv_bh > uv_h)
            memset(dst_uv + uv_h * venc_buf_w, 128, (uv_bh - uv_h) * venc_buf_w);
    }
    cam_cache_civac(venc_yuv_kva, y_sz + uv_sz);

    /* Optional force-keyframe */
    if (req->flags & 1u) {
        struct tbvenc_ap_set_param fi;
        memset(&fi, 0, sizeof(fi));
        fi.msg_id = TBVENC_AP_SET_PARAM;
        fi.ctx_id = 1u;
        fi.vcu_inst_addr = venc_inst_addr;
        fi.param_id = TBVENC_SET_PARAM_FORCE_INTRA;
        (void)tbvenc_send_cmd(&fi, sizeof(fi), TBVENC_VCU_PARAM_DONE, 1000);
    }

    vm_offset_t bs_kva  = venc_pool_kva + venc_bs_off;
    uint64_t    bs_iova = venc_sw_iova + venc_bs_off;
    venc_put_done = 0; venc_put_bs_size = 0; venc_put_is_key = 0; venc_put_flags = 0;
    venc_ack_bs_size = 0; venc_ack_is_key = 0; venc_ack_state = 0;

    uint32_t seq = ++venc_seq;
    venc_vsi->venc.venc_bs_va    = TBVENC_BS_TAG + seq;
    venc_vsi->venc.venc_fb_va    = TBVENC_FB_TAG + seq;
    venc_vsi->venc.timestamp     = req->timestamp;
    venc_vsi->venc.fb_num_planes = 2u;
    venc_vsi->venc.index         = seq;
    venc_vsi->venc.input_addr[0] = venc_yuv_iova;
    venc_vsi->venc.input_addr[1] = venc_yuv_iova + y_sz;
    venc_vsi->venc.fb_dma[0]     = venc_yuv_iova;
    venc_vsi->venc.fb_dma[1]     = venc_yuv_iova + y_sz;
    venc_vsi->venc.bs_addr       = bs_iova;
    venc_vsi->venc.bs_dma        = bs_iova;
    venc_vsi->meta_size          = 0;
    venc_vsi->meta_addr          = 0;
    venc_vsi->qpmap_size         = 0;
    venc_vsi->qpmap_addr         = 0;
    venc_vsi->dynamicparams_size = 0;
    venc_vsi->dynamicparams_addr = 0;
    venc_vsi->general_buf_fd     = -1;
    venc_vsi->general_buf_size   = 0;
    cam_cache_civac((vm_offset_t)venc_vsi, sizeof(*venc_vsi));

    struct tbvenc_ap_enc enc;
    memset(&enc, 0, sizeof(enc));
    enc.msg_id        = TBVENC_AP_ENCODE;
    enc.ctx_id        = 1u;
    enc.vcu_inst_addr = venc_inst_addr;
    enc.input_size[0] = y_sz;
    enc.input_size[1] = uv_sz;
    enc.bs_size       = TBVENC_BS_SLOT_SIZE;
    enc.fb_num_planes = 2u;
    enc.bs_mode       = TBVENC_BS_MODE_FRAME;

    uint64_t t0 = mach_absolute_time();
    int err = tbvenc_send_cmd(&enc, sizeof(enc), TBVENC_VCU_ENCODE_DONE, 3000);
    if (err) {
        printf("tb375fc-venc: ENCODE fail err=%d rx=0x%x st=%d\n", err, venc_cmd_rx_id, venc_cmd_status);
        tbvenc_dump_vcp_log("ENCODE_FAIL");
        req->status = (uint32_t)err;
        return err;
    }

    /* Wait for VCP to finish HW encode and deliver output via PUT_BUFFER IPI
     * (tbvenc_handle_rx drains vsi->list_free only after PUT_BUFFER arrives,
     * avoiding premature reads before VCP finishes flushing bs_size[idx]). */
    if (!venc_put_done) {
        for (unsigned us = 0; us < 5000 && !venc_put_done; us += 50) {
            tbvcp_poll_mailboxes();
            if (venc_put_done) break;
            delay(50);
        }
        for (unsigned ms = 0; ms < 3000 && !venc_put_done; ms++) {
            tbvcp_poll_mailboxes();
            if (venc_put_done) break;
            IOSleep(1);
        }
    }
    if (!venc_put_done) {
        printf("tb375fc-venc: PUT_BUFFER timeout seq=%u ring r=%d w=%d c=%d c0_irq=0x%x\n",
            seq, venc_vsi->list_free.read_idx, venc_vsi->list_free.write_idx,
            venc_vsi->list_free.count, vcp_rd32(venc_core0, TBVENC_IRQ_STATUS_OFF));
        tbvenc_dump_vcp_log("PUT_TIMEOUT");
        req->status = ETIMEDOUT;
        return ETIMEDOUT;
    }
    uint64_t dt_ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - t0, &dt_ns);

    uint32_t bs_len = venc_put_bs_size;
    uint32_t is_key = venc_put_is_key;
    req->bs_len      = bs_len;
    req->is_keyframe = is_key;
    req->encode_us   = (uint32_t)(dt_ns / 1000ULL);
    req->status      = 0;

    if (bs_len > 0) {
        if (bs_len > TBVENC_BS_SLOT_SIZE) return EOVERFLOW;
        cam_cache_civac(bs_kva, bs_len + 64u);
        uint32_t copy_len = (bs_len <= req->bs_cap) ? bs_len : req->bs_cap;
        if (is_user && req->dst_bs && copy_len > 0) {
            int ce = copyout((const void *)bs_kva, (user_addr_t)req->dst_bs, copy_len);
            if (ce) return ce;
        } else if (!is_user && k_bs && copy_len > 0) {
            memcpy(k_bs, (const void *)bs_kva, copy_len);
        }
    }
    return 0;
}

/* Built-in SMPTE NV12 test pattern generator (with scrolling phase per frame) */
static void
tbvenc_gen_smpte_nv12(uint8_t *y_buf, uint8_t *uv_buf, uint32_t w, uint32_t h, uint32_t frame_idx)
{
    static const uint8_t bar_y[8] = { 235, 210, 170, 145, 106,  81,  41,  16 };
    static const uint8_t bar_u[8] = { 128,  16, 166,  54, 202,  90, 240, 128 };
    static const uint8_t bar_v[8] = { 128, 146,  16,  34, 222, 240, 110, 128 };
    uint32_t shift = (frame_idx * 32u) % w;
    for (uint32_t y = 0; y < h; y++) {
        uint8_t *row = y_buf + y * w;
        for (uint32_t x = 0; x < w; x++) {
            uint32_t sx = (x + shift) % w;
            uint32_t b = (sx * 8u) / w;
            row[x] = bar_y[b & 7u];
        }
    }
    for (uint32_t y = 0; y < h / 2u; y++) {
        uint8_t *row = uv_buf + y * w;
        for (uint32_t x = 0; x < w; x += 2u) {
            uint32_t sx = (x + shift) % w;
            uint32_t b = (sx * 8u) / w;
            row[x]     = bar_u[b & 7u];
            row[x + 1] = bar_v[b & 7u];
        }
    }
}

/* Built-in hardware encode + optional VDEC hardware loopback selftest */
static int
tbvenc_selftest_locked(uint32_t codec_id, uint32_t w, uint32_t h, uint32_t nframes, int loopback)
{
    uint32_t y_sz = w * h, uv_sz = y_sz / 2u;
    vm_offset_t src_kva = 0, bs_kva = 0;
    uint32_t bs_cap = 2u * 1024u * 1024u;
    if (kmem_alloc(kernel_map, &src_kva, y_sz + uv_sz, KMA_NONE, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS)
        return ENOMEM;
    if (kmem_alloc(kernel_map, &bs_kva, bs_cap, KMA_NONE, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
        kmem_free(kernel_map, src_kva, y_sz + uv_sz);
        return ENOMEM;
    }

    struct tbvenc_open_req oreq;
    memset(&oreq, 0, sizeof(oreq));
    oreq.codec_id = codec_id;
    oreq.width    = w;
    oreq.height   = h;
    oreq.fps      = 30;
    oreq.gop_size = 30;
    int err = tbvenc_session_open_locked(&oreq);
    if (err) {
        kmem_free(kernel_map, bs_kva, bs_cap);
        kmem_free(kernel_map, src_kva, y_sz + uv_sz);
        return err;
    }

    /* Save encoded AUs (hdr + frame0) for VDEC loopback */
    uint32_t au0_len = 0;
    uint8_t *au0_buf = (uint8_t *)bs_kva;
    uint64_t tot_us = 0, tot_bytes = 0;

    for (uint32_t f = 0; f < nframes; f++) {
        tbvenc_gen_smpte_nv12((uint8_t *)src_kva, (uint8_t *)src_kva + y_sz, w, h, f);
        struct tbvenc_encode_req ereq;
        memset(&ereq, 0, sizeof(ereq));
        ereq.y_stride  = w;
        ereq.uv_stride = w;
        ereq.bs_cap    = 1024u * 1024u;
        ereq.timestamp = (uint64_t)f * 33333ULL;
        ereq.flags     = 0u; /* frame 0 is IDR automatically */
        uint8_t *dst = (f == 0 && venc_hdr_len > 0) ? (au0_buf + venc_hdr_len) : (au0_buf + 512u * 1024u);
        if (f == 0 && venc_hdr_len > 0) memcpy(au0_buf, venc_hdr_buf, venc_hdr_len);

        err = tbvenc_encode_frame_locked(&ereq, 0,
            (const uint8_t *)src_kva, (const uint8_t *)src_kva + y_sz, dst);
        if (err) {
            printf("tb375fc-venc: selftest frame %u FAIL err=%d\n", f, err);
            break;
        }
        tot_us += ereq.encode_us;
        tot_bytes += ereq.bs_len;
        if (f == 0) {
            /* If firmware already prepended SPS/PPS (starts with 00 00 00 01), check if dup needed */
            if (venc_hdr_len > 0 && ereq.bs_len >= 4 &&
                !(dst[0] == 0 && dst[1] == 0 && dst[2] == 0 && dst[3] == 1 &&
                  ((codec_id == TBVENC_CODEC_H264 && (dst[4] & 0x1f) == 7) ||
                   (codec_id == TBVENC_CODEC_H265 && ((dst[4] >> 1) & 0x3f) == 32)))) {
                au0_len = venc_hdr_len + ereq.bs_len;
            } else {
                memcpy(au0_buf, dst, ereq.bs_len);
                au0_len = ereq.bs_len;
            }
        }
        printf("tb375fc-venc: selftest f=%u/%u %ux%u len=%u key=%u us=%u hdr=%02x%02x%02x%02x%02x%02x\n",
            f, nframes, w, h, ereq.bs_len, ereq.is_keyframe, ereq.encode_us,
            ereq.bs_len > 0 ? dst[0] : 0, ereq.bs_len > 1 ? dst[1] : 0,
            ereq.bs_len > 2 ? dst[2] : 0, ereq.bs_len > 3 ? dst[3] : 0,
            ereq.bs_len > 4 ? dst[4] : 0, ereq.bs_len > 5 ? dst[5] : 0);
    }

    tbvenc_session_close_locked();

    if (!err && tot_us > 0) {
        uint64_t avg_us = tot_us / nframes;
        uint64_t fps10  = (10000000ULL) / (avg_us ? avg_us : 1ULL);
        printf("tb375fc-venc: selftest ENCODE PASS codec=%u %ux%u frames=%u tot=%lluB avg=%llu.%llums (%llu.%llu fps)\n",
            codec_id, w, h, nframes, (unsigned long long)tot_bytes,
            (unsigned long long)(avg_us / 1000), (unsigned long long)((avg_us % 1000) / 100),
            (unsigned long long)(fps10 / 10), (unsigned long long)(fps10 % 10));
    }

    /* Optional hardware VDEC loopback decode on the encoded IDR frame! */
    if (!err && loopback && au0_len >= 16u && !vdec_sess_open) {
        uint32_t dec_codec = (codec_id == TBVENC_CODEC_H264) ? TBVDEC_CODEC_H264 : TBVDEC_CODEC_HEVC;
        int derr = tbvdec_session_open_locked(dec_codec);
        if (!derr) {
            derr = tbvdec_submit_au_locked(au0_buf, au0_len, 1000ULL, 1u, 0);
            struct tbvdec_frame_req freq;
            memset(&freq, 0, sizeof(freq));
            int ferr = derr ? derr : tbvdec_pop_frame_locked(&freq, 0);
            printf("tb375fc-venc: VDEC LOOPBACK %s codec=%u au=%uB dec=%ux%u y_crc=0x%08x uv_crc=0x%08x err=%d\n",
                (!derr && !ferr && freq.pic_w == w && freq.pic_h == h) ? "PASS" : "FAIL",
                dec_codec, au0_len, freq.pic_w, freq.pic_h, freq.y_crc32, freq.uv_crc32,
                derr ? derr : ferr);
            tbvdec_session_close_locked();
            if (derr || ferr) err = derr ? derr : ferr;
        } else {
            printf("tb375fc-venc: VDEC LOOPBACK open fail err=%d\n", derr);
            err = derr;
        }
    }

    kmem_free(kernel_map, bs_kva, bs_cap);
    kmem_free(kernel_map, src_kva, y_sz + uv_sz);
    return err;
}

/* /dev/hakios-venc cdevsw */
static int
tbvenc_dev_open(dev_t dev, int flags, int devtype, struct proc *p)
{
#pragma unused(dev, flags, devtype, p)
    if (!vcp_lock) return ENXIO;
    lck_mtx_lock(vcp_lock);
    if (venc_dev_opened) { lck_mtx_unlock(vcp_lock); return EBUSY; }
    venc_dev_opened = 1;
    lck_mtx_unlock(vcp_lock);
    return 0;
}

static int
tbvenc_dev_close(dev_t dev, int flags, int devtype, struct proc *p)
{
#pragma unused(dev, flags, devtype, p)
    if (!vcp_lock) return 0;
    lck_mtx_lock(vcp_lock);
    tbvenc_session_close_locked();
    venc_dev_opened = 0;
    lck_mtx_unlock(vcp_lock);
    return 0;
}

static int
tbvenc_dev_ioctl(dev_t dev, u_long cmd, caddr_t data, int fflag, struct proc *p)
{
#pragma unused(dev, fflag, p)
    if (!vcp_lock) return ENXIO;
    lck_mtx_lock(vcp_lock);
    int err = 0;
    switch (cmd) {
    case TBVENC_IOC_OPEN:
        err = tbvenc_session_open_locked((struct tbvenc_open_req *)data);
        break;
    case TBVENC_IOC_GET_HDR: {
        struct tbvenc_hdr_req *req = (struct tbvenc_hdr_req *)data;
        req->bs_len = venc_hdr_len;
        if (venc_hdr_len > 0 && req->dst_bs && req->bs_cap > 0) {
            uint32_t n = (venc_hdr_len <= req->bs_cap) ? venc_hdr_len : req->bs_cap;
            err = copyout(venc_hdr_buf, (user_addr_t)req->dst_bs, n);
        }
        break;
    }
    case TBVENC_IOC_ENCODE:
        err = tbvenc_encode_frame_locked((struct tbvenc_encode_req *)data, 1, NULL, NULL, NULL);
        break;
    case TBVENC_IOC_CLOSE:
        tbvenc_session_close_locked();
        break;
    default:
        err = ENOTTY;
        break;
    }
    lck_mtx_unlock(vcp_lock);
    return err;
}

static const struct cdevsw tbvenc_cdevsw = {
    .d_open     = tbvenc_dev_open,
    .d_close    = tbvenc_dev_close,
    .d_read     = eno_rdwrt,
    .d_write    = eno_rdwrt,
    .d_ioctl    = tbvenc_dev_ioctl,
    .d_stop     = eno_stop,
    .d_reset    = eno_reset,
    .d_select   = eno_select,
    .d_mmap     = eno_mmap,
    .d_strategy = eno_strat,
    .d_type     = 0,
};

static void
tbvenc_dev_register(void)
{
    int major = cdevsw_add(-1, &tbvenc_cdevsw);
    if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, 0, 0, 0666, "hakios-venc") == NULL) {
        printf("tb375fc-venc: failed to create /dev/hakios-venc\n");
        return;
    }
    printf("tb375fc-venc: /dev/hakios-venc registered (MT6897 VCP+VENC H.264/HEVC/HEIF)\n");
}

static int
tbvenc_probe_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int val = venc_probe_state;
    int r = sysctl_handle_int(oidp, &val, 0, req);
    if (r || !req->newptr) return r;
    if (!vcp_lock) return ENXIO;
    lck_mtx_lock(vcp_lock);
    int err = 0;
    if (val == 0) {
        tbvenc_session_close_locked();
        venc_probe_state = 0;
    } else if (val == 1) {
        err = tbvenc_selftest_locked(TBVENC_CODEC_H264, 640u, 480u, 5u, 1);
        venc_probe_state = err ? -err : 0;
    } else if (val == 2) {
        err = tbvenc_selftest_locked(TBVENC_CODEC_H265, 1920u, 1080u, 5u, 1);
        venc_probe_state = err ? -err : 0;
    } else if (val == 3) {
        err = tbvenc_selftest_locked(TBVENC_CODEC_H265, 3840u, 2160u, 3u, 0);
        venc_probe_state = err ? -err : 0;
    } else if (val == 4) {
        /* Safe diagnostic: OPEN + VCP log dump + safe VENC_CORE0 register peek + CLOSE */
        struct tbvenc_open_req oreq;
        memset(&oreq, 0, sizeof(oreq));
        oreq.codec_id = TBVENC_CODEC_H264;
        oreq.width = 640u; oreq.height = 480u; oreq.fps = 30u; oreq.gop_size = 30u;
        err = tbvenc_session_open_locked(&oreq);
        if (!err) {
            tbvenc_dump_vcp_log("OPEN_OK");
            printf("tb375fc-venc: about to read core0+0x00 and core0+0x5c\n");
            IOSleep(20);
            uint32_t r0 = vcp_rd32(venc_core0, 0x000u);
            uint32_t r5c = vcp_rd32(venc_core0, TBVENC_IRQ_STATUS_OFF);
            printf("tb375fc-venc: core0 r0=0x%x irq_sta=0x%x\n", r0, r5c);
            IOSleep(20);
            tbvenc_session_close_locked();
            tbvenc_dump_vcp_log("CLOSED");
        }
        venc_probe_state = err ? -err : 0;
    } else {
        err = EINVAL;
    }
    lck_mtx_unlock(vcp_lock);
    return err;
}
SYSCTL_PROC(_kern, OID_AUTO, tbvenc_probe, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, tbvenc_probe_sysctl, "I", "TB375FC MT6897 VENC probe (0=stop,1=h264_480p,2=hevc_1080p,3=hevc_4k)");

#endif /* TB375FC_VENC_H */
