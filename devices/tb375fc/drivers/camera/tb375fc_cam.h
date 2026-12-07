/*
 * TB375FC MT6897 Dual-Camera driver:
 *   - Rear  (sensor=1, i2c-4 @ 0x11b71000, slave 0x36): OV13B10 (13 MP, Chip ID 0x560d42,
 *       2104x1560 @ 30 fps 2x2 binned MIPI RAW10,
 *       CSI port 1 @ 0x11c88000 -> seninf3 -> mux1 -> cam-mux 0 -> camsv1 -> larb14 -> mdp_iommu)
 *   - Front (sensor=2, i2c-9 @ 0x11cc1000, slave 0x36): SC820CS (8 MP,  Chip ID 0xd154,
 *       1632x1224 @ 30 fps 2x2 binned MIPI RAW10,
 *       CSI port 0 @ 0x11c80000 -> seninf1 -> mux1 -> cam-mux 0 -> camsv1 -> larb14 -> mdp_iommu)
 *
 * Exposes /dev/hakios-camera (RWFRAME1 MIPI RAW10, dynamic Back/Front switching, AE/gain)
 * for iPadOS mediaserverd (libhakios.media.dylib / Camera.app), powered strictly
 * on-demand (zero boot impact; powered down on close and on orderly LOS return).
 *
 * References:
 *   - work/references/buntos-TB375FC (origin/main):
 *       0054-pmdomain-mediatek-add-MT6897-power-domains.patch (CAM_VCORE, CAM_MAIN, CSI_RX)
 *       0211/0213/0250/0251-iommu-mediatek (MT6897 35-bit ARMv7s + EL2 hyp-mmu type 2)
 *       0243-media-i2c-add-a-driver-for-the-SmartSens-SC820CS.patch (init/1632x1224/AE/gain)
 *       0246-clk-mediatek-add-the-MT6897-camera-clock-gates.patch (camsys_main, cam_vcore)
 *       0249-media-mediatek-add-a-driver-for-the-MT6897-sensor-interface.patch (MT6897 SENINF)
 *       0253-media-mediatek-add-a-driver-for-the-MT6897-camsv.patch (MT6897 CAMSV1 RAW10 DMA)
 *   - work/references/lenovo-mt8792-modules:
 *       drivers/media/platform/mtkcam/imgsensor/src-v4l2/common/ov13b10_mipi_raw/
 *         (ov13b10_Sensor_setting.h, ov13b10mipiraw_Sensor.c)
 *       drivers/media/platform/mtkcam/camsys/isp7sp/cam/mtk_csi_phy_3_0/mtk_cam-seninf-hw_phy_3_0.c
 *         (CSI_PORT_1 -> SENINF_3, SENINF_TOP_CTRL2 bit 1, SENINF_TOP_MUX1_SRC_SEL=2)
 *       drivers/clk/mediatek/clk-mt6897.c (CLK_TOP_SENINF_SEL & CLK_TOP_SENINF1_SEL)
 */
#ifndef TB375FC_CAM_H
#define TB375FC_CAM_H

#include <kern/clock.h>
#include <kern/locks.h>
#include <miscfs/devfs/devfs.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <vm/vm_kern.h>

extern uint64_t kvtophys(vm_offset_t va);
extern uint64_t mach_absolute_time(void);

#define TBCAM_TOPCK_PHYS    0x10000000u
#define TBCAM_GPIO_PHYS     0x10005000u
#define TBCAM_INFRA_PHYS    0x1002c000u
#define TBCAM_I2C4_PHYS     0x11b71000u
#define TBCAM_IMPEN_PHYS    0x11b74000u
#define TBCAM_ANARX_PHYS    0x11c80000u /* 64 KiB: +0x0000 CSI0 (port 0), +0x8000 CSI1 (port 1) */
#define TBCAM_I2C9_PHYS     0x11cc1000u
#define TBCAM_IMPES_PHYS    0x11cc4000u
#define TBCAM_CAMSYS_PHYS   0x1a000000u /* 12 KiB: +0x0000 camsys_main, +0x2000 smi-larb14 */
#define TBCAM_SENINF0_PHYS  0x1a00e000u /* 12 KiB: TOP, SENINF1 (+0x0000), SENINF3 (+0x2000), MUX1 (+0x0d00) */
#define TBCAM_SENINFC_PHYS  0x1a025000u /* 4 KiB: CAM_MUX0 (+0x000), GCSR (+0xf00) */
#define TBCAM_CAMSV_B_PHYS  0x1a100000u /* camsv1 outer */
#define TBCAM_CAMSV_I_PHYS  0x1a108000u /* camsv1 inner */
#define TBCAM_CAMSV_D_PHYS  0x1a110000u /* camsv1 dma outer */
#define TBCAM_CAMSV_Q_PHYS  0x1a120000u /* camsv1 cq */
#define TBCAM_CAMVC_PHYS    0x1b204000u /* cam_vcore */
#define TBCAM_SPM_PHYS      0x1c001000u
#define TBCAM_MIOMMU_PHYS   0x1e810000u /* mdp_iommu (translates LARB14 CAMSV1) */

/* MT6368 (SPMI SID 5) VSIM2 1.8V (DOVDD) & VIBR 2.8V (Rear VCM AFVDD) */
#define TBCAM_VSIM2_SID     5u
#define TBCAM_VSIM2_EN      0x1b96u
#define TBCAM_VSIM2_VOSEL   0x1d91u
#define TBCAM_VSIM2_1V8     4u
#define TBCAM_VIBR_EN       0x1c31u
#define TBCAM_VIBR_VOSEL    0x1d99u
#define TBCAM_VIBR_2V8      9u /* ldo_volt_table1[9] = 2800000 uV */
#define TBCAM_VCM_ADDR      0x0cu /* GT9772B on i2c-4 (0x18 >> 1) */

/* TOPCKGEN registers */
#define TBCAM_CLK_UPD0      0x0004u
#define TBCAM_CLK_UPD1      0x0008u
#define TBCAM_CLK_UPD2      0x000cu
#define TBCAM_CLK_CFG_3     0x0040u /* CAMTG2_SEL: bits [19:16], pdn 23, upd0 bit 14 (Rear MCLK) */
#define TBCAM_CLK_CFG_4     0x0050u /* CAMTG4_SEL: bits [3:0],   pdn 7,  upd0 bit 16 (Front MCLK) */
#define TBCAM_CLK_CFG_8     0x0090u /* SENINF_SEL [11:8] pdn 15 upd1 b2; SENINF1_SEL [19:16] pdn 23 upd1 b3 */
#define TBCAM_CLK_CFG_21    0x0160u /* CAM_SEL [3:0] pdn 7 upd2 b22; CAMTM_SEL [10:8] pdn 15 upd2 b23 */

/* GPIOs */
#define TBCAM_PIN_AVDD      36u
#define TBCAM_PIN_DVDD_F    37u
#define TBCAM_PIN_DVDD_R    38u
#define TBCAM_PIN_RST_R     116u
#define TBCAM_PIN_RST_F     118u
#define TBCAM_PIN_MCLK_R    124u
#define TBCAM_PIN_MCLK_F    126u

/* Per-sensor frame geometry (MIPI RAW10) */
#define TBCAM_SENSOR_REAR   1u /* OV13B10 (Back) */
#define TBCAM_SENSOR_FRONT  2u /* SC820CS (Front) */

#define TBCAM_R_W           2104u
#define TBCAM_R_H           1560u
#define TBCAM_R_STRIDE      2640u /* ALIGN(2104 * 10 / 8, 16) = 2640 */
#define TBCAM_R_BYTES       (TBCAM_R_STRIDE * TBCAM_R_H) /* 4,118,400 */

#define TBCAM_R_FULL_W      4208u
#define TBCAM_R_FULL_H      3120u
#define TBCAM_R_FULL_STRIDE 5264u /* ALIGN(4208 * 10 / 8, 16) = 5264 */
#define TBCAM_R_FULL_BYTES  (TBCAM_R_FULL_STRIDE * TBCAM_R_FULL_H) /* 16,423,680 */

#define TBCAM_F_W           1632u
#define TBCAM_F_H           1224u
#define TBCAM_F_STRIDE      2048u /* ALIGN(1632 * 10 / 8, 16) = 2048 */
#define TBCAM_F_BYTES       (TBCAM_F_STRIDE * TBCAM_F_H) /* 2,506,752 */

#define TBCAM_F_FULL_W      3264u
#define TBCAM_F_FULL_H      2448u
#define TBCAM_F_FULL_STRIDE 4080u /* ALIGN(3264 * 10 / 8, 16) = 4080 */
#define TBCAM_F_FULL_BYTES  (TBCAM_F_FULL_STRIDE * TBCAM_F_FULL_H) /* 9,987,840 */

#define TBCAM_EEPROM_ADDR   0x50u /* 8-bit 0xA0 on both i2c-4 (Rear) and i2c-9 (Front) */
#define TBCAM_EEPROM_BYTES  2048u /* Covers 0x0000..0x0794 (module + AWB + AF + 1868B LSC) */

/* /dev/hakios-camera ABI (matches userland/src/hakios.camera.h) */
#define TBCAM_MAGIC         "RWFRAME1"
#define TBCAM_NO_FOCUS      0xffffffffu
#define TBCAM_CMD_EXPOSURE  1u
#define TBCAM_CMD_KEEP      2u
#define TBCAM_CMD_SENSOR    3u
#define TBCAM_CMD_FOCUS     4u

struct tbcam_frame_hdr {
    char     magic[8];
    uint32_t header_bytes;
    uint32_t width, height;
    uint32_t stride;
    uint32_t format;          /* 1: MIPI RAW10 */
    uint32_t bayer;           /* 3: BGGR (both OV13B10 & SC820CS) */
    uint32_t black;           /* 64 (OV13B10) / 65 (SC820CS) */
    uint64_t sequence;
    uint64_t time;
    uint32_t exposure_lines;
    uint32_t line_ns;
    uint32_t gain;
    uint32_t gain_unity;
    uint32_t gain_max;
    uint32_t frame_lines;
    uint32_t frame_lines_min;
    uint32_t frame_lines_max;
    uint32_t margin;
    uint32_t sensor;
    uint32_t focus;
    uint32_t reserved[5];
};

struct tbcam_command {
    uint32_t command;
    uint32_t bytes;
    uint32_t a, b, c, d;
};

struct tbcam_mode_info {
    uint32_t sensor;
    uint32_t full_res; /* 0 = 2x2 binned preview, 1 = full-res 13MP/8MP */
    uint32_t width, height, stride, frame_bytes;
    uint32_t bayer, black;
    uint32_t line_ns;
    uint32_t gain_unity, gain_max;
    uint32_t vts_min, vts_max, margin;
    uint32_t def_exp;
    int      csi_port; /* 0 = CSI0/SENINF1, 1 = CSI1/SENINF3 */
};

static const struct tbcam_mode_info tbcam_modes[4] = {
    { /* 0: Rear OV13B10 2104x1560 @ 30fps (binned) */
        .sensor = TBCAM_SENSOR_REAR, .full_res = 0,
        .width = TBCAM_R_W, .height = TBCAM_R_H, .stride = TBCAM_R_STRIDE, .frame_bytes = TBCAM_R_BYTES,
        .bayer = 3u, .black = 64u, .line_ns = 10500u,
        .gain_unity = 1024u, .gain_max = 15872u,
        .vts_min = 3196u, .vts_max = 0x7fffu, .margin = 8u, .def_exp = 1552u,
        .csi_port = 1,
    },
    { /* 1: Front SC820CS 1632x1224 @ 30fps (binned) */
        .sensor = TBCAM_SENSOR_FRONT, .full_res = 0,
        .width = TBCAM_F_W, .height = TBCAM_F_H, .stride = TBCAM_F_STRIDE, .frame_bytes = TBCAM_F_BYTES,
        .bayer = 3u, .black = 65u, .line_ns = 13333u,
        .gain_unity = 1024u, .gain_max = 16384u,
        .vts_min = 2500u, .vts_max = 0x7fffu, .margin = 8u, .def_exp = 1200u,
        .csi_port = 0,
    },
    { /* 2: Rear OV13B10 4208x3120 @ 30fps (13 MP full-res) */
        .sensor = TBCAM_SENSOR_REAR, .full_res = 1,
        .width = TBCAM_R_FULL_W, .height = TBCAM_R_FULL_H, .stride = TBCAM_R_FULL_STRIDE, .frame_bytes = TBCAM_R_FULL_BYTES,
        .bayer = 3u, .black = 64u, .line_ns = 10500u,
        .gain_unity = 1024u, .gain_max = 15872u,
        .vts_min = 3196u, .vts_max = 0x7fffu, .margin = 8u, .def_exp = 1552u,
        .csi_port = 1,
    },
    { /* 3: Front SC820CS 3264x2448 @ 30fps (8 MP full-res) */
        .sensor = TBCAM_SENSOR_FRONT, .full_res = 1,
        .width = TBCAM_F_FULL_W, .height = TBCAM_F_FULL_H, .stride = TBCAM_F_FULL_STRIDE, .frame_bytes = TBCAM_F_FULL_BYTES,
        .bayer = 3u, .black = 65u, .line_ns = 13333u,
        .gain_unity = 1024u, .gain_max = 16384u,
        .vts_min = 2500u, .vts_max = 0x7fffu, .margin = 8u, .def_exp = 1200u,
        .csi_port = 0,
    },
};

static inline const struct tbcam_mode_info *
tbcam_mode_for(uint32_t sensor, uint32_t full_res)
{
    if (sensor == TBCAM_SENSOR_FRONT)
        return full_res ? &tbcam_modes[3] : &tbcam_modes[1];
    return full_res ? &tbcam_modes[2] : &tbcam_modes[0];
}

static lck_grp_t *cam_lck_grp;
static lck_mtx_t *cam_lock;

static vm_offset_t cam_topck, cam_gpio, cam_infra, cam_spm;
static vm_offset_t cam_i2c4, cam_impen, cam_i2c9, cam_impes;
static vm_offset_t cam_camsys, cam_sen0, cam_senc, cam_anarx;
static vm_offset_t cam_sv_b, cam_sv_i, cam_sv_d, cam_sv_q, cam_vcore, cam_miommu;

static vm_offset_t cam_buf_va[2], cam_pt_va;
static uint64_t cam_buf_pa[2], cam_buf_iova[2], cam_pt_pa;
static uint32_t cam_buf_cap;
static int cam_iommu_ready;
static uint64_t cam_hyp_en;

/* Factory EEPROM cache (Wingtech OV13B10 & SC820CS @ 0x50) */
static uint8_t cam_eeprom_rear[TBCAM_EEPROM_BYTES];
static uint8_t cam_eeprom_front[TBCAM_EEPROM_BYTES];
static int cam_eeprom_rear_ok, cam_eeprom_front_ok;
static uint16_t cam_rear_af_inf, cam_rear_af_macro;

/* Streaming state (protected by cam_lock) */
static int cam_open_cnt;
static int cam_streaming;
static int cam_cur_buf;
static uint32_t cam_last_wcnt;
static uint64_t cam_seq;
static uint32_t cam_cur_sensor = TBCAM_SENSOR_REAR; /* 1=Back OV13B10, 2=Front SC820CS */
static uint32_t cam_cur_full = 0; /* 0=binned, 1=full-res 13MP/8MP */
static uint32_t cam_active_sensor = TBCAM_SENSOR_REAR;
static uint32_t cam_active_full = 0;
static uint32_t cam_exp_lines = 1552u;
static uint32_t cam_gain = 1024u;
static uint32_t cam_vts = 3196u;
static int cam_exp_dirty;
static uint32_t cam_pend_lines, cam_pend_gain, cam_pend_vts;
static uint32_t cam_last_frame_bytes = TBCAM_F_BYTES;

/* Saved LK state while streaming */
static uint8_t cam_sv_vsim2_en, cam_sv_vsim2_vosel;
static uint8_t cam_sv_vibr_en, cam_sv_vibr_vosel;
static int cam_vibr_on, cam_vcm_ok;
static uint32_t cam_focus_pos;
static uint32_t cam_sv_imp_en, cam_sv_imp_es, cam_sv_cfg8, cam_sv_cfg21;
static uint32_t cam_sv_mmu_048, cam_sv_mmu_110;

static char cam_status[320] = "ready (/dev/hakios-camera dual OV13B10+SC820CS; kern.tbcam_probe=1..5)";
static uint32_t cam_probes;
static uint64_t cam_total_frames;

static inline uint32_t cam_rd32(vm_offset_t base, uint32_t off) { return *(volatile uint32_t *)(base + off); }
static inline void cam_wr32(vm_offset_t base, uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(base + off) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}
static inline void cam_upd32(vm_offset_t base, uint32_t off, uint32_t mask, uint32_t val)
{
    cam_wr32(base, off, (cam_rd32(base, off) & ~mask) | (val & mask));
}
static inline uint16_t cam_rd16(vm_offset_t base, uint32_t off) { return *(volatile uint16_t *)(base + off); }
static inline void cam_wr16(vm_offset_t base, uint32_t off, uint16_t v)
{
    *(volatile uint16_t *)(base + off) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline uint64_t
cam_smc4(uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3)
{
    register uint64_t x0 __asm__("x0") = fid;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "x4","x5","x6","x7","memory");
    return x0;
}

static void
cam_cache_civac(vm_offset_t va, size_t len)
{
    vm_offset_t p = va & ~63ULL, end = va + len;
    __asm__ volatile("dsb sy" ::: "memory");
    for (; p < end; p += 64) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void
cam_gpio_set_mode(unsigned pin, uint32_t mode)
{
    uint32_t off = 0x300u + (pin / 8u) * 0x10u;
    unsigned shift = (pin % 8u) * 4u;
    cam_wr32(cam_gpio, off + 8u, 0x7u << shift);
    if (mode & 0x7u) cam_wr32(cam_gpio, off + 4u, (mode & 0x7u) << shift);
}

static void
cam_gpio_set_out(unsigned pin, int high)
{
    uint32_t bank = pin / 32u;
    uint32_t bit = 1u << (pin % 32u);
    cam_gpio_set_mode(pin, 0);
    cam_wr32(cam_gpio, 0x000u + bank * 0x10u + 4u, bit);
    cam_wr32(cam_gpio, 0x100u + bank * 0x10u + (high ? 4u : 8u), bit);
}

static int
cam_spmi_xfer(uint8_t sid, uint16_t addr, int write, uint8_t *val)
{
    if (!r_pmif) return -1;
    int got = 0;
    for (int t = 0; t < 200; t++) {
        if (__sync_bool_compare_and_swap(&k_hold, 0, 1)) { got = 1; break; }
        IOSleep(5);
    }
    if (!got) return -1;
    IOSleep(6);

    int err = -1;
    if (((cam_rd32(r_pmif, 0x8a8) >> 1) & 7u) == 6u) cam_wr32(r_pmif, 0x8a4, 1);
    uint64_t end = b_uptime_ms() + 10;
    while (((cam_rd32(r_pmif, 0x8a8) >> 1) & 7u) != 0 && b_uptime_ms() < end) delay(5);
    if (((cam_rd32(r_pmif, 0x8a8) >> 1) & 7u) != 0) goto out;

    if (write) cam_wr32(r_pmif, 0x884, *val);
    cam_wr32(r_pmif, 0x880, (3u << 30) | (write ? (1u << 29) : 0u) | ((uint32_t)sid << 24) | addr);

    unsigned want = write ? 0u : 6u;
    end = b_uptime_ms() + 10;
    while (((cam_rd32(r_pmif, 0x8a8) >> 1) & 7u) != want && b_uptime_ms() < end) delay(5);
    if (((cam_rd32(r_pmif, 0x8a8) >> 1) & 7u) != want || (cam_rd32(r_pmif, 0x8a8) & (1u << 18))) goto out;

    if (!write) {
        *val = (uint8_t)(cam_rd32(r_pmif, 0x894) & 0xffu);
        cam_wr32(r_pmif, 0x8a4, 1);
        end = b_uptime_ms() + 10;
        while (((cam_rd32(r_pmif, 0x8a8) >> 1) & 7u) != 0 && b_uptime_ms() < end) delay(5);
    }
    err = 0;
out:
    if (((cam_rd32(r_pmif, 0x8a8) >> 1) & 7u) == 6u) cam_wr32(r_pmif, 0x8a4, 1);
    __sync_lock_release(&k_hold);
    return err;
}

static int
cam_i2c_rd16(vm_offset_t i2c, uint8_t addr7, uint16_t reg16, uint8_t *out, unsigned n)
{
    uint16_t ctrl = cam_rd16(i2c, I_CTRL);
    cam_wr16(i2c, I_CTRL, (ctrl & ~(IC_DIRCHG | IC_RS | IC_DMA | IC_DMAACK | IC_ASYNC)) | IC_DIRCHG | IC_RS);
    cam_wr16(i2c, I_SLAVE1, (uint16_t)(addr7 << 1));
    cam_wr16(i2c, I_ISTAT, IS_HSNACK | IS_ACKERR | IS_ARB | IS_COMP | (1u << 9) | (1u << 4));
    cam_wr16(i2c, I_FIFOCLR, 1);
    cam_wr16(i2c, I_IMASK, 0);
    cam_wr16(i2c, I_TLEN, 2);
    cam_wr16(i2c, I_TLENAUX, (uint16_t)n);
    cam_wr16(i2c, I_TACLEN, 2);
    *(volatile uint8_t *)(i2c + I_DATA) = (uint8_t)(reg16 >> 8);
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint8_t *)(i2c + I_DATA) = (uint8_t)(reg16 & 0xff);
    __asm__ volatile("dsb sy" ::: "memory");
    cam_wr16(i2c, I_START, 1);

    uint64_t t0 = b_uptime_ms();
    uint16_t st = 0;
    for (;;) {
        st = cam_rd16(i2c, I_ISTAT);
        if (st & (IS_COMP | IS_ACKERR | IS_HSNACK | IS_ARB)) break;
        if (b_uptime_ms() - t0 > 25) { cam_wr16(i2c, I_FIFOCLR, 1); return -2; }
        delay(20);
    }
    cam_wr16(i2c, I_ISTAT, st);
    if (st & (IS_ACKERR | IS_HSNACK | IS_ARB)) { cam_wr16(i2c, I_FIFOCLR, 1); return -1; }
    for (unsigned i = 0; i < n; i++) out[i] = *(volatile uint8_t *)(i2c + I_DATA);
    return 0;
}

static int
cam_i2c_wr16_8(vm_offset_t i2c, uint8_t addr7, uint16_t reg16, uint8_t val)
{
    uint16_t ctrl = cam_rd16(i2c, I_CTRL);
    cam_wr16(i2c, I_CTRL, ctrl & ~(IC_DIRCHG | IC_RS | IC_DMA | IC_DMAACK | IC_ASYNC));
    cam_wr16(i2c, I_SLAVE1, (uint16_t)(addr7 << 1));
    cam_wr16(i2c, I_ISTAT, IS_HSNACK | IS_ACKERR | IS_ARB | IS_COMP | (1u << 9) | (1u << 4));
    cam_wr16(i2c, I_FIFOCLR, 1);
    cam_wr16(i2c, I_IMASK, 0);
    cam_wr16(i2c, I_TLEN, 3);
    cam_wr16(i2c, I_TACLEN, 1);
    *(volatile uint8_t *)(i2c + I_DATA) = (uint8_t)(reg16 >> 8);
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint8_t *)(i2c + I_DATA) = (uint8_t)(reg16 & 0xff);
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint8_t *)(i2c + I_DATA) = val;
    __asm__ volatile("dsb sy" ::: "memory");
    cam_wr16(i2c, I_START, 1);

    uint64_t t0 = b_uptime_ms();
    uint16_t st = 0;
    for (;;) {
        st = cam_rd16(i2c, I_ISTAT);
        if (st & (IS_COMP | IS_ACKERR | IS_HSNACK | IS_ARB)) break;
        if (b_uptime_ms() - t0 > 25) { cam_wr16(i2c, I_FIFOCLR, 1); return -2; }
        delay(20);
    }
    cam_wr16(i2c, I_ISTAT, st);
    if (st & (IS_ACKERR | IS_HSNACK | IS_ARB)) { cam_wr16(i2c, I_FIFOCLR, 1); return -1; }
    return 0;
}

static int
cam_i2c_rd8(vm_offset_t i2c, uint8_t addr7, uint8_t reg8, uint8_t *out)
{
    uint16_t ctrl = cam_rd16(i2c, I_CTRL);
    cam_wr16(i2c, I_CTRL, (ctrl & ~(IC_DIRCHG | IC_RS | IC_DMA | IC_DMAACK | IC_ASYNC)) | IC_DIRCHG | IC_RS);
    cam_wr16(i2c, I_SLAVE1, (uint16_t)(addr7 << 1));
    cam_wr16(i2c, I_ISTAT, IS_HSNACK | IS_ACKERR | IS_ARB | IS_COMP | (1u << 9) | (1u << 4));
    cam_wr16(i2c, I_FIFOCLR, 1);
    cam_wr16(i2c, I_IMASK, 0);
    cam_wr16(i2c, I_TLEN, 1);
    cam_wr16(i2c, I_TLENAUX, 1);
    cam_wr16(i2c, I_TACLEN, 2);
    *(volatile uint8_t *)(i2c + I_DATA) = reg8;
    __asm__ volatile("dsb sy" ::: "memory");
    cam_wr16(i2c, I_START, 1);

    uint64_t t0 = b_uptime_ms();
    uint16_t st = 0;
    for (;;) {
        st = cam_rd16(i2c, I_ISTAT);
        if (st & (IS_COMP | IS_ACKERR | IS_HSNACK | IS_ARB)) break;
        if (b_uptime_ms() - t0 > 25) { cam_wr16(i2c, I_FIFOCLR, 1); return -2; }
        delay(20);
    }
    cam_wr16(i2c, I_ISTAT, st);
    if (st & (IS_ACKERR | IS_HSNACK | IS_ARB)) { cam_wr16(i2c, I_FIFOCLR, 1); return -1; }
    *out = *(volatile uint8_t *)(i2c + I_DATA);
    return 0;
}

static int
cam_i2c_wr8_8(vm_offset_t i2c, uint8_t addr7, uint8_t reg8, uint8_t val)
{
    uint16_t ctrl = cam_rd16(i2c, I_CTRL);
    cam_wr16(i2c, I_CTRL, ctrl & ~(IC_DIRCHG | IC_RS | IC_DMA | IC_DMAACK | IC_ASYNC));
    cam_wr16(i2c, I_SLAVE1, (uint16_t)(addr7 << 1));
    cam_wr16(i2c, I_ISTAT, IS_HSNACK | IS_ACKERR | IS_ARB | IS_COMP | (1u << 9) | (1u << 4));
    cam_wr16(i2c, I_FIFOCLR, 1);
    cam_wr16(i2c, I_IMASK, 0);
    cam_wr16(i2c, I_TLEN, 2);
    cam_wr16(i2c, I_TACLEN, 1);
    *(volatile uint8_t *)(i2c + I_DATA) = reg8;
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint8_t *)(i2c + I_DATA) = val;
    __asm__ volatile("dsb sy" ::: "memory");
    cam_wr16(i2c, I_START, 1);

    uint64_t t0 = b_uptime_ms();
    uint16_t st = 0;
    for (;;) {
        st = cam_rd16(i2c, I_ISTAT);
        if (st & (IS_COMP | IS_ACKERR | IS_HSNACK | IS_ARB)) break;
        if (b_uptime_ms() - t0 > 25) { cam_wr16(i2c, I_FIFOCLR, 1); return -2; }
        delay(20);
    }
    cam_wr16(i2c, I_ISTAT, st);
    if (st & (IS_ACKERR | IS_HSNACK | IS_ARB)) { cam_wr16(i2c, I_FIFOCLR, 1); return -1; }
    return 0;
}

static int
cam_vcm_set_pos(uint32_t pos)
{
    if (pos > 1023u) pos = 1023u;
    int r = cam_i2c_wr8_8(cam_i2c4, TBCAM_VCM_ADDR, 0x03, (uint8_t)((pos >> 8) & 0x03u));
    if (!r) r = cam_i2c_wr8_8(cam_i2c4, TBCAM_VCM_ADDR, 0x04, (uint8_t)(pos & 0xffu));
    if (!r) cam_focus_pos = pos;
    return r;
}

static void
cam_vcm_ramp_to(uint32_t target, uint32_t step)
{
    if (!cam_vcm_ok) return;
    if (target > 1023u) target = 1023u;
    uint32_t cur = cam_focus_pos;
    while (cur != target) {
        if (cur < target) cur = (target - cur > step) ? (cur + step) : target;
        else cur = (cur - target > step) ? (cur - step) : target;
        if (cam_vcm_set_pos(cur)) break;
        if (cur != target) IOSleep(5);
    }
}

struct cam_reg8 { uint16_t reg; uint8_t val; };

/* SmartSens SC820CS register tables (reference: buntOS 0243 sc820cs.c) */
static const struct cam_reg8 sc820cs_init_tbl[] = {
    {0x36e9,0x80},{0x37f9,0x80},{0x36e9,0x24},{0x37f9,0x24},{0x301f,0x0e},
    {0x3205,0xc7},{0x3211,0x04},{0x3270,0x00},{0x3271,0x00},{0x3272,0x00},
    {0x3273,0x03},{0x3301,0x08},{0x3303,0x10},{0x3306,0x84},{0x3309,0x88},
    {0x330a,0x01},{0x330b,0x0c},{0x330c,0x10},{0x330d,0x18},{0x330e,0x30},
    {0x3314,0x15},{0x331f,0x79},{0x3326,0x0e},{0x3327,0x0a},{0x3329,0x0b},
    {0x3333,0x10},{0x3334,0x40},{0x335d,0x60},{0x3364,0x56},{0x336c,0xce},
    {0x3390,0x08},{0x3391,0x09},{0x3392,0x0f},{0x3393,0x10},{0x3394,0x20},
    {0x3395,0x28},{0x33ad,0x3c},{0x33af,0x70},{0x33b2,0x70},{0x33b3,0x40},
    {0x349f,0x1e},{0x34a6,0x09},{0x34a7,0x0f},{0x34a8,0x30},{0x34a9,0x20},
    {0x34f8,0x1f},{0x34f9,0x08},{0x3637,0x43},{0x363c,0x8d},{0x3670,0x4a},
    {0x3674,0xf6},{0x3675,0xdc},{0x3676,0xcc},{0x367c,0x09},{0x367d,0x0f},
    {0x3690,0x34},{0x3691,0x44},{0x3692,0x55},{0x3698,0x86},{0x3699,0x8d},
    {0x369a,0x99},{0x369b,0xb7},{0x369c,0x0f},{0x369d,0x1f},{0x36a2,0x09},
    {0x36a3,0x0b},{0x36a4,0x0f},{0x36b0,0x48},{0x36b1,0x38},{0x36b2,0x41},
    {0x370f,0x01},{0x3724,0xc1},{0x3771,0x07},{0x3772,0x03},{0x3773,0x63},
    {0x377a,0x08},{0x377b,0x0f},{0x3901,0x04},{0x3903,0xa0},{0x3905,0x8d},
    {0x391d,0x01},{0x3926,0x23},{0x393f,0x80},{0x3940,0x00},{0x3941,0x00},
    {0x3942,0x00},{0x3943,0x63},{0x3944,0x5f},{0x3e00,0x01},{0x3e01,0x38},
    {0x3e02,0x00},{0x4401,0x13},{0x4402,0x03},{0x4403,0x0e},{0x4404,0x28},
    {0x4405,0x34},{0x4407,0x0e},{0x440c,0x42},{0x440d,0x42},{0x440e,0x32},
    {0x440f,0x53},{0x4412,0x01},{0x4424,0x01},{0x442d,0x00},{0x442e,0x00},
    {0x4509,0x28},{0x450d,0x18},{0x451d,0xc8},{0x4526,0x09},{0x5000,0x0e},
    {0x550e,0x00},{0x550f,0xbc},{0x5780,0x66},{0x578d,0x40},{0x57aa,0xeb},
};

static const struct cam_reg8 sc820cs_1632_tbl[] = {
    {0x3200,0x00},{0x3201,0x00},{0x3202,0x00},{0x3203,0x00},{0x3204,0x0c},
    {0x3205,0xc7},{0x3206,0x09},{0x3207,0x9f},{0x3208,0x06},{0x3209,0x60},
    {0x320a,0x04},{0x320b,0xc8},{0x320c,0x06},{0x320d,0xe0},{0x320e,0x09},
    {0x320f,0xc4},{0x3210,0x00},{0x3211,0x04},{0x3212,0x00},{0x3213,0x04},
    {0x3214,0x00},{0x3215,0x31},{0x3220,0x01},{0x3215,0x31},{0x5000,0x4e},
    {0x5900,0xf1},{0x5901,0x04},
};

/* SmartSens SC820CS 3264x2448@30fps full-res (reference: lenovo-mt8792-modules sc820cs_Sensor_setting.h) */
static const struct cam_reg8 sc820cs_3264_tbl[] = {
    {0x3200,0x00},{0x3201,0x00},{0x3202,0x00},{0x3203,0x00},{0x3204,0x0c},
    {0x3205,0xc7},{0x3206,0x09},{0x3207,0x9f},{0x3208,0x0c},{0x3209,0xc0},
    {0x320a,0x09},{0x320b,0x90},{0x320c,0x06},{0x320d,0xe0},{0x320e,0x09},
    {0x320f,0xc4},{0x3210,0x00},{0x3211,0x04},{0x3212,0x00},{0x3213,0x08},
    {0x3214,0x00},{0x3215,0x11},{0x3220,0x00},{0x5000,0x0e},{0x5900,0x01},
    {0x5901,0x00},
};

static const struct cam_reg8 sc820cs_testpat_tbl[] = {
    {0x4501,0xcc},{0x3902,0x85},{0x3908,0x00},{0x3909,0xff},{0x390a,0xff},{0x391d,0x18},
};

/* OmniVision OV13B10 register tables (reference: lenovo-mt8792-modules ov13b10_Sensor_setting.h) */
static const struct cam_reg8 ov13b10_init_tbl[] = {
    {0x0303,0x01},{0x0305,0x46},{0x0321,0x00},{0x0323,0x04},{0x0324,0x01},
    {0x0325,0x50},{0x0326,0x81},{0x0327,0x04},{0x3011,0x7c},{0x3012,0x07},
    {0x3013,0x32},{0x3107,0x23},{0x3501,0x0c},{0x3502,0x10},{0x3504,0x08},
    {0x3508,0x07},{0x3509,0xc0},{0x3600,0x16},{0x3601,0x54},{0x3612,0x4e},
    {0x3620,0x00},{0x3621,0x68},{0x3622,0x66},{0x3623,0x03},{0x3662,0x92},
    {0x3666,0xbb},{0x3667,0x44},{0x366e,0xff},{0x366f,0xf3},{0x3675,0x44},
    {0x3676,0x00},{0x367f,0xe9},{0x3681,0x32},{0x3682,0x1f},{0x3683,0x0b},
    {0x3684,0x0b},{0x3704,0x0f},{0x3706,0x40},{0x3708,0x3b},{0x3709,0x72},
    {0x370b,0xa2},{0x3714,0x24},{0x371a,0x3e},{0x3725,0x42},{0x3739,0x12},
    {0x3767,0x00},{0x377a,0x0d},{0x3789,0x18},{0x3790,0x40},{0x3791,0xa2},
    {0x37c2,0x04},{0x37c3,0xf1},{0x37d9,0x0c},{0x37da,0x02},{0x37dc,0x02},
    {0x37e1,0x04},{0x37e2,0x0a},{0x3800,0x00},{0x3801,0x00},{0x3802,0x00},
    {0x3803,0x08},{0x3804,0x10},{0x3805,0x8f},{0x3806,0x0c},{0x3807,0x47},
    {0x3808,0x10},{0x3809,0x70},{0x380a,0x0c},{0x380b,0x30},{0x380c,0x04},
    {0x380d,0x98},{0x380e,0x0c},{0x380f,0x7c},{0x3811,0x0f},{0x3813,0x08},
    {0x3814,0x01},{0x3815,0x01},{0x3816,0x01},{0x3817,0x01},{0x381f,0x08},
    {0x3820,0x88},{0x3821,0x00},{0x3822,0x14},{0x3823,0x18},{0x3827,0x01},
    {0x382e,0xe6},{0x3c80,0x00},{0x3c87,0x01},{0x3c8c,0x19},{0x3c8d,0x1c},
    {0x3ca0,0x00},{0x3ca1,0x00},{0x3ca2,0x00},{0x3ca3,0x00},{0x3ca4,0x50},
    {0x3ca5,0x11},{0x3ca6,0x01},{0x3ca7,0x00},{0x3ca8,0x00},{0x4008,0x02},
    {0x4009,0x0f},{0x400a,0x01},{0x400b,0x19},{0x4011,0x21},{0x4017,0x08},
    {0x4019,0x04},{0x401a,0x58},{0x4032,0x1e},{0x4050,0x02},{0x4051,0x09},
    {0x405e,0x00},{0x4066,0x02},{0x4501,0x00},{0x4502,0x10},{0x4505,0x00},
    {0x4800,0x64},{0x481b,0x3e},{0x481f,0x30},{0x4825,0x34},{0x4837,0x0e},
    {0x484b,0x01},{0x4883,0x02},{0x5000,0xff},{0x5001,0x0f},{0x5045,0x20},
    {0x5046,0x20},{0x5047,0xa4},{0x5048,0x20},{0x5049,0xa4},
};

static const struct cam_reg8 ov13b10_2104_tbl[] = {
    {0x0305,0x23},{0x3501,0x06},{0x3502,0x10},{0x3662,0x88},{0x3714,0x28},
    {0x3739,0x10},{0x37c2,0x14},{0x37d9,0x06},{0x37e2,0x0c},{0x37e4,0x00},
    {0x3800,0x00},{0x3801,0x00},{0x3802,0x00},{0x3803,0x08},{0x3804,0x10},
    {0x3805,0x8f},{0x3806,0x0c},{0x3807,0x47},{0x3808,0x08},{0x3809,0x38},
    {0x380a,0x06},{0x380b,0x18},{0x380c,0x04},{0x380d,0x98},{0x380e,0x0c},
    {0x380f,0x7c},{0x3811,0x07},{0x3813,0x04},{0x3814,0x03},{0x3815,0x01},
    {0x3816,0x03},{0x3817,0x01},{0x381f,0x08},{0x3820,0x8b},{0x3821,0x00},
    {0x3c8c,0x18},{0x4008,0x00},{0x4009,0x05},{0x4050,0x00},{0x4051,0x05},
    {0x4501,0x08},{0x4505,0x04},{0x4837,0x1d},{0x5000,0xfd},{0x5001,0x0d},
    {0x0327,0x04},{0x3621,0x68},{0x3622,0x66},{0x3623,0x03},{0x3f02,0x0f},
    {0x3f03,0x00},{0x37c5,0x00},{0x4500,0x0a},
};

/* OmniVision OV13B10 4208x3120@30fps 13MP full-res (reference: lenovo-mt8792-modules ov13b10_Sensor_setting.h) */
static const struct cam_reg8 ov13b10_4208_tbl[] = {
    {0x0305,0x46},{0x3501,0x0c},{0x3502,0x10},{0x3662,0x92},{0x3714,0x24},
    {0x3739,0x12},{0x37c2,0x04},{0x37d9,0x0c},{0x37e2,0x0a},{0x37e4,0x04},
    {0x3800,0x00},{0x3801,0x00},{0x3802,0x00},{0x3803,0x08},{0x3804,0x10},
    {0x3805,0x8f},{0x3806,0x0c},{0x3807,0x47},{0x3808,0x10},{0x3809,0x70},
    {0x380a,0x0c},{0x380b,0x30},{0x380c,0x04},{0x380d,0x98},{0x380e,0x0c},
    {0x380f,0x7c},{0x3811,0x0f},{0x3813,0x08},{0x3814,0x01},{0x3815,0x01},
    {0x3816,0x01},{0x3817,0x01},{0x381f,0x08},{0x3820,0x88},{0x3821,0x00},
    {0x3c8c,0x19},{0x4008,0x02},{0x4009,0x0f},{0x4050,0x02},{0x4051,0x09},
    {0x4501,0x00},{0x4505,0x00},{0x4837,0x0e},{0x5000,0xff},{0x5001,0x0f},
    {0x0327,0x05},{0x3621,0x28},{0x3622,0xe6},{0x3623,0x00},{0x3f02,0x2a},
    {0x3f03,0x10},{0x37c5,0x00},{0x4500,0x0a},
};

/* Wingtech factory EEPROM read & verification (reference: lenovo-mt8792-modules cam_cal_config.c) */
static int
cam_read_eeprom(vm_offset_t i2c, uint8_t *dst, const char *label, uint16_t *af_inf_out, uint16_t *af_mac_out)
{
    for (uint32_t off = 0; off < TBCAM_EEPROM_BYTES; off += 8u) {
        if (cam_i2c_rd16(i2c, TBCAM_EEPROM_ADDR, (uint16_t)off, dst + off, 8u) != 0) {
            printf("tb375fc-cam: %s EEPROM@0x50 read fail at 0x%04x\n", label, off);
            return -1;
        }
    }
    uint32_t awb_sum = 0, af_sum = 0, lsc_sum = 0;
    for (uint32_t i = 0x20u; i < 0x3cu; i++) awb_sum += dst[i];
    awb_sum = (awb_sum % 0xffu) + 1u;
    for (uint32_t i = 0x3eu; i < 0x46u; i++) af_sum += dst[i];
    af_sum = (af_sum % 0xffu) + 1u;
    for (uint32_t i = 0x48u; i < 0x794u; i++) lsc_sum += dst[i];
    lsc_sum = (lsc_sum % 0xffu) + 1u;

    int awb_ok = (dst[0x1f] == 0x01u && awb_sum == dst[0x3c]);
    int af_ok  = (dst[0x3d] == 0x01u && af_sum == dst[0x46]);
    int lsc_ok = (dst[0x47] == 0x01u && lsc_sum == dst[0x794]);

    uint16_t ur  = ((uint16_t)dst[0x2c] << 8) | dst[0x2d];
    uint16_t ugr = ((uint16_t)dst[0x2e] << 8) | dst[0x2f];
    uint16_t ugb = ((uint16_t)dst[0x30] << 8) | dst[0x31];
    uint16_t ub  = ((uint16_t)dst[0x32] << 8) | dst[0x33];
    uint16_t gr  = ((uint16_t)dst[0x34] << 8) | dst[0x35];
    uint16_t ggr = ((uint16_t)dst[0x36] << 8) | dst[0x37];
    uint16_t ggb = ((uint16_t)dst[0x38] << 8) | dst[0x39];
    uint16_t gb  = ((uint16_t)dst[0x3a] << 8) | dst[0x3b];
    uint16_t af_inf = ((uint16_t)dst[0x3e] << 8) | dst[0x3f];
    uint16_t af_mac = ((uint16_t)dst[0x40] << 8) | dst[0x41];
    if (af_ok && af_inf_out && af_mac_out && af_inf < 1024u && af_mac < 1024u) {
        *af_inf_out = af_inf;
        *af_mac_out = af_mac;
    }
    printf("tb375fc-cam: %s EEPROM@0x50 awb_ok=%d(u=%u/%u/%u/%u g=%u/%u/%u/%u) af_ok=%d(inf=%u mac=%u) lsc_ok=%d mod=0x%02x%02x%02x%02x\n",
        label, awb_ok, ur, ugr, ugb, ub, gr, ggr, ggb, gb,
        af_ok, af_inf, af_mac, lsc_ok, dst[0x01], dst[0x02], dst[0x03], dst[0x04]);
    return 0;
}

static int
cam_i2c_wr_tbl(vm_offset_t i2c, uint8_t addr7, const struct cam_reg8 *tbl, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        int r = cam_i2c_wr16_8(i2c, addr7, tbl[i].reg, tbl[i].val);
        if (r) {
            printf("tb375fc-cam: i2c wr fail idx=%u reg=0x%04x val=0x%02x r=%d\n", i, tbl[i].reg, tbl[i].val, r);
            return r;
        }
    }
    return 0;
}

static void
cam_sc820cs_apply_exp(uint32_t lines, uint32_t gain, uint32_t vts)
{
    if (vts < 2500u) vts = 2500u;
    if (vts > 0x7fffu) vts = 0x7fffu;
    if (lines < 4u) lines = 4u;
    if (lines > vts - 8u) lines = vts - 8u;
    if (gain < 1024u) gain = 1024u;
    if (gain > 16384u) gain = 16384u;

    int rc = 0;
    rc |= cam_i2c_wr16_8(cam_i2c9, 0x36, 0x320e, (uint8_t)((vts >> 8) & 0x7fu));
    rc |= cam_i2c_wr16_8(cam_i2c9, 0x36, 0x320f, (uint8_t)(vts & 0xffu));

    uint32_t exp_reg = (lines * 2u) << 4;
    rc |= cam_i2c_wr16_8(cam_i2c9, 0x36, 0x3e00, (uint8_t)((exp_reg >> 16) & 0xffu));
    rc |= cam_i2c_wr16_8(cam_i2c9, 0x36, 0x3e01, (uint8_t)((exp_reg >> 8) & 0xffu));
    rc |= cam_i2c_wr16_8(cam_i2c9, 0x36, 0x3e02, (uint8_t)(exp_reg & 0xffu));

    static const struct { uint32_t g; uint8_t code; } steps[5] = {
        { 1024u, 0x00u }, { 2048u, 0x08u }, { 4096u, 0x09u }, { 8192u, 0x0bu }, { 16384u, 0x0fu }
    };
    unsigned idx = 0;
    for (unsigned i = 4; i > 0; i--) {
        if (gain >= steps[i].g) { idx = i; break; }
    }
    uint32_t fine = (gain * 1024u) / steps[idx].g;
    rc |= cam_i2c_wr16_8(cam_i2c9, 0x36, 0x3e08, steps[idx].code);
    rc |= cam_i2c_wr16_8(cam_i2c9, 0x36, 0x3e07, (uint8_t)((fine >> 3) & 0xffu));

    if (rc == 0) {
        cam_exp_lines = lines;
        cam_gain = gain;
        cam_vts = vts;
    }
}

static void
cam_ov13b10_apply_exp(uint32_t lines, uint32_t gain, uint32_t vts)
{
    if (vts < 3196u) vts = 3196u;
    if (vts > 0x7fffu) vts = 0x7fffu;
    if (lines < 4u) lines = 4u;
    if (lines > vts - 8u) lines = vts - 8u;
    if (gain < 1024u) gain = 1024u;
    if (gain > 15872u) gain = 15872u;

    uint32_t g_reg = (gain * 256u) / 1024u; /* OV13B10 get_gain2reg: 1x = 0x0100, 15.5x = 0x0f80 */

    int rc = 0;
    rc |= cam_i2c_wr16_8(cam_i2c4, 0x36, 0x3208, 0x00); /* group hold start */
    rc |= cam_i2c_wr16_8(cam_i2c4, 0x36, 0x3822, 0x14);
    rc |= cam_i2c_wr16_8(cam_i2c4, 0x36, 0x380e, (uint8_t)((vts >> 8) & 0xffu));
    rc |= cam_i2c_wr16_8(cam_i2c4, 0x36, 0x380f, (uint8_t)(vts & 0xffu));
    rc |= cam_i2c_wr16_8(cam_i2c4, 0x36, 0x3500, (uint8_t)((lines >> 16) & 0xffu));
    rc |= cam_i2c_wr16_8(cam_i2c4, 0x36, 0x3501, (uint8_t)((lines >> 8) & 0xffu));
    rc |= cam_i2c_wr16_8(cam_i2c4, 0x36, 0x3502, (uint8_t)(lines & 0xffu));
    rc |= cam_i2c_wr16_8(cam_i2c4, 0x36, 0x3508, (uint8_t)((g_reg >> 8) & 0xffu));
    rc |= cam_i2c_wr16_8(cam_i2c4, 0x36, 0x3509, (uint8_t)(g_reg & 0xffu));
    rc |= cam_i2c_wr16_8(cam_i2c4, 0x36, 0x3208, 0x10);
    rc |= cam_i2c_wr16_8(cam_i2c4, 0x36, 0x3208, 0xa0); /* group hold launch */

    if (rc == 0) {
        cam_exp_lines = lines;
        cam_gain = gain;
        cam_vts = vts;
    }
}

static void
cam_apply_exp(uint32_t sensor, uint32_t lines, uint32_t gain, uint32_t vts)
{
    if (sensor == TBCAM_SENSOR_REAR) cam_ov13b10_apply_exp(lines, gain, vts);
    else cam_sc820cs_apply_exp(lines, gain, vts);
}

/* ---- SPM MT6897 camera power domains (reference: buntOS 0054) ---- */
static void
cam_spm_pd(uint32_t ctl_off, int on, int has_sram, const char *name)
{
    uint32_t v = cam_rd32(cam_spm, ctl_off);
    if (on) {
        cam_wr32(cam_spm, ctl_off, v | (1u << 2));
        uint64_t end = b_uptime_ms() + 50;
        while (!(cam_rd32(cam_spm, ctl_off) & (1u << 30)) && b_uptime_ms() < end) delay(10);
        cam_wr32(cam_spm, ctl_off, cam_rd32(cam_spm, ctl_off) | (1u << 3));
        end = b_uptime_ms() + 50;
        while (!(cam_rd32(cam_spm, ctl_off) & (1u << 31)) && b_uptime_ms() < end) delay(10);
        cam_wr32(cam_spm, ctl_off, cam_rd32(cam_spm, ctl_off) & ~(1u << 4));
        cam_wr32(cam_spm, ctl_off, cam_rd32(cam_spm, ctl_off) & ~(1u << 1));
        delay(2);
        cam_wr32(cam_spm, ctl_off, cam_rd32(cam_spm, ctl_off) | (1u << 0));
        if (has_sram) {
            cam_wr32(cam_spm, ctl_off, cam_rd32(cam_spm, ctl_off) & ~(1u << 8));
            end = b_uptime_ms() + 50;
            while ((cam_rd32(cam_spm, ctl_off) & (1u << 12)) && b_uptime_ms() < end) delay(10);
        }
    } else {
        if (has_sram) {
            cam_wr32(cam_spm, ctl_off, v | (1u << 8));
            uint64_t end = b_uptime_ms() + 50;
            while (!(cam_rd32(cam_spm, ctl_off) & (1u << 12)) && b_uptime_ms() < end) delay(10);
        }
        cam_wr32(cam_spm, ctl_off, cam_rd32(cam_spm, ctl_off) | (1u << 1));
        cam_wr32(cam_spm, ctl_off, cam_rd32(cam_spm, ctl_off) | (1u << 4));
        cam_wr32(cam_spm, ctl_off, cam_rd32(cam_spm, ctl_off) & ~(1u << 0));
        cam_wr32(cam_spm, ctl_off, cam_rd32(cam_spm, ctl_off) & ~(1u << 2));
        cam_wr32(cam_spm, ctl_off, cam_rd32(cam_spm, ctl_off) & ~(1u << 3));
        uint64_t end = b_uptime_ms() + 50;
        while ((cam_rd32(cam_spm, ctl_off) & ((1u << 30) | (1u << 31))) && b_uptime_ms() < end) delay(10);
    }
    (void)name;
}

static void
cam_bp_clr(uint32_t clr_off, uint32_t sta_off, uint32_t mask)
{
    cam_wr32(cam_infra, clr_off, mask);
    uint64_t end = b_uptime_ms() + 20;
    while ((cam_rd32(cam_infra, sta_off) & mask) && b_uptime_ms() < end) delay(5);
}

static void
cam_bp_set(uint32_t set_off, uint32_t sta_off, uint32_t mask)
{
    cam_wr32(cam_infra, set_off, mask);
    uint64_t end = b_uptime_ms() + 20;
    while (((cam_rd32(cam_infra, sta_off) & mask) != mask) && b_uptime_ms() < end) delay(5);
}

/* ---- MT6897 SENINF CSI-2 port 0 (SENINF1) & port 1 (SENINF3) ---- */
static void
cam_seninf_ana_pwr(vm_offset_t ana, uint32_t half, int on)
{
    cam_upd32(ana, half + 0x20, 0x3f0000u, 0);
    cam_upd32(ana, half + 0x00, (1u << 1), 0);
    cam_upd32(ana, half + 0x00, (1u << 0), 0);
    delay(200);
    if (!on) return;
    cam_upd32(ana, half + 0x00, (1u << 0), (1u << 0));
    delay(30);
    cam_upd32(ana, half + 0x00, (1u << 1), (1u << 1));
    delay(2);
    cam_upd32(ana, half + 0x20, 0x3f0000u, 0x3f0000u);
    delay(2);
}

static void
cam_seninf_ana_init(vm_offset_t ana, uint32_t half)
{
    cam_upd32(ana, half + 0x04, 0x7u, 4u);
    cam_upd32(ana, half + 0x04, 0x70u, 4u << 4);
    cam_upd32(ana, half + 0x08, 0x07000000u, 4u << 24);
    cam_upd32(ana, half + 0x08, 0x70000000u, 4u << 28);
    cam_upd32(ana, half + 0x04, 0x0f00u, 8u << 8);
    cam_upd32(ana, half + 0x04, 0x00070000u, 2u << 16);
    cam_upd32(ana, half + 0x14, 0x3u, 1u);
    cam_upd32(ana, half + 0x14, 0xcu, 1u << 2);
    cam_upd32(ana, half + 0x14, (1u << 6), (1u << 6));
    cam_upd32(ana, half + 0x14, 0xff30u, 0);
    for (unsigned i = 0; i < 3; i++) {
        cam_upd32(ana, half + 0x08 + 4 * i, 0x1fu, 0x10u);
        cam_upd32(ana, half + 0x08 + 4 * i, 0x1f00u, 0x10u << 8);
    }
    cam_upd32(ana, half + 0x00, (3u << 21), 0);
    cam_upd32(ana, half + 0x08, (3u << 16), 0);
    for (unsigned i = 0; i < 2; i++) {
        uint32_t r = half + 0x18 + 4 * i;
        cam_upd32(ana, r, (0x3fu << 24), (4u << 24));
        cam_upd32(ana, r, 0x3fu, 9u);
        cam_upd32(ana, r, (0x3fu << 8), (9u << 8));
        cam_upd32(ana, r, (0x3fu << 16), (9u << 16));
    }
    cam_upd32(ana, half + 0x20, 0xffffu, 0x400u);
}

static void
cam_seninf_cammux_page(uint32_t w, uint32_t h, uint8_t dt)
{
    cam_upd32(cam_senc, 0x04, 0x1fu, 0);
    cam_upd32(cam_senc, 0x04, (0x3fu << 8), ((uint32_t)dt << 8));
    cam_upd32(cam_senc, 0x04, (1u << 7) | (1u << 15), (1u << 7) | (1u << 15));
    cam_upd32(cam_senc, 0x04, (0x7u << 24), 0);
    cam_upd32(cam_senc, 0x20, 0x1fu, 0);
    cam_upd32(cam_senc, 0x20, (1u << 7), (1u << 7));
    cam_upd32(cam_senc, 0x24, 0x3fu, dt);
    cam_upd32(cam_senc, 0x24, (1u << 7), (1u << 7));
    cam_upd32(cam_senc, 0x00, 0x7fu, 0);
    cam_upd32(cam_senc, 0x14, 0xffffu, w);
    cam_upd32(cam_senc, 0x14, 0xffff0000u, h << 16);
    cam_upd32(cam_senc, 0x00, (0x7u << 8), (3u << 8));
    cam_upd32(cam_senc, 0x00, (1u << 7), (1u << 7));
    cam_wr32(cam_senc, 0x0c, 0x103u);
    cam_upd32(cam_senc, 0x00, (0x7fu << 16), 0);
}

static void
cam_seninf_start(int port, uint32_t w, uint32_t h)
{
    const uint8_t dt = 0x2bu;
    const uint32_t seninf_idx = port ? 2u : 0u; /* CSI_PORT_0 -> SENINF_1 (0), CSI_PORT_1 -> SENINF_3 (2) */
    const uint32_t sen_off = seninf_idx * 0x1000u;
    const vm_offset_t ana = cam_anarx + (port ? 0x8000u : 0x0000u);
    const uint32_t top_bit = 1u << (port ? 1u : 0u);

    cam_upd32(cam_sen0, 0x0d00, 1u, 0);
    cam_upd32(cam_senc, 0x00, (0x7fu << 16) | 0x7fu | (1u << 7), (0x7fu << 16) | 0x7fu);
    cam_wr32(cam_senc, 0x0c, 0x103u);

    cam_upd32(cam_sen0, sen_off + 0x0210, (1u << 4), (1u << 4)); delay(2);
    cam_upd32(cam_sen0, sen_off + 0x0210, (1u << 4), 0);
    cam_upd32(ana, 0x4000, 1u, 1u); delay(2);
    cam_upd32(ana, 0x4000, 1u, 0);

    for (unsigned i = 0; i < 8; i++) cam_wr32(cam_sen0, sen_off + 0x0a20 + 4 * i, 0);
    for (unsigned i = 0; i < 4; i++) cam_wr32(cam_sen0, sen_off + 0x0a60 + 4 * i, 0);
    cam_wr32(ana, 0x5110, 0);
    cam_wr32(ana, 0x5104, 0x2bu | (0x2cu << 8) | (0x2du << 16) | (0x2eu << 24));
    cam_wr32(cam_sen0, sen_off + 0x0a20, ((uint32_t)dt << 16) | (1u << 4) | 1u);
    cam_upd32(cam_sen0, sen_off + 0x0a60, (1u << 8), (1u << 8));

    cam_seninf_ana_init(ana, 0x0000);
    cam_seninf_ana_init(ana, 0x1000);

    for (unsigned i = 0; i < 4; i++) {
        cam_upd32(ana, 0x2020 + 4 * i, (0xffu << 18) | (0x3ffu << 8) | 0xffu | (1u << 29) | (1u << 28),
            (40u << 18) | (64u << 8) | (1u << 29) | (1u << 28));
    }
    for (unsigned i = 0; i < 2; i++) {
        cam_upd32(ana, 0x2010 + 4 * i, (0xffu << 16) | 0xffu | (1u << 28), (40u << 16) | (1u << 28));
    }
    cam_upd32(ana, 0x2050, (1u << 8), (1u << 8));
    for (unsigned i = 0; i < 4; i++) cam_upd32(ana, 0x2060 + 4 * i, 1u, 0);
    cam_upd32(ana, 0x3018, (1u << 4), (1u << 4));

    cam_upd32(ana, 0x4000, (1u << 16), 0);
    cam_upd32(ana, 0x4040, 0x303u, 1u);
    cam_upd32(ana, 0x5004, 1u, 0);
    cam_upd32(ana, 0x5000, 0xfu, 0xfu);
    cam_upd32(ana, 0x5004, (1u << 16) | 0x3bfu,
        (1u << 1) | (1u << 2) | (1u << 4) | (1u << 5) | (1u << 7));
    cam_upd32(ana, 0x5010, 0xfffff91fu, 0x1fu | (1u << 8));
    cam_wr32(ana, 0x50c0, (1u << 31));
    cam_upd32(ana, 0x50e0, (1u << 17), (1u << 17));
    cam_upd32(ana, 0x5008, 0x7ffu, 0);

    cam_upd32(cam_sen0, 0x0004, top_bit, top_bit);
    cam_upd32(cam_sen0, sen_off + 0x0210, 1u, 1u);
    cam_upd32(cam_sen0, sen_off + 0x0200, 1u, 1u);

    cam_upd32(ana, 0x00f4, 0x3fff00f4u, (4u << 4) | (3u << 20) | (1u << 2) | (4u << 16) | (4u << 24));
    cam_upd32(ana, 0x00f0, 0xf0u, 2u << 4);
    for (unsigned hidx = 0; hidx < 2; hidx++) {
        uint32_t half = hidx ? 0x1000u : 0x0000u;
        cam_upd32(ana, half + 0x00, (1u << 20) | (7u << 12) | (7u << 8), (7u << 8));
    }
    cam_upd32(ana, 0x0000, (1u << 14), (1u << 14));
    cam_upd32(ana, 0x0000, (3u << 6), (3u << 6));
    cam_upd32(ana, 0x1000, (3u << 6), (3u << 6));
    for (unsigned hidx = 0; hidx < 2; hidx++) {
        uint32_t half = hidx ? 0x1000u : 0x0000u;
        cam_upd32(ana, half + 0x14, 0xff7fu, (1u << 6) | (1u << 2));
        cam_seninf_ana_pwr(ana, half, 1);
    }

    cam_upd32(ana, 0x2000, 0xf03u, 0xf01u);
    cam_wr32(ana, 0x2004, (1u << 31) | 2u | (0u << 4) | (1u << 8) | (3u << 12) | (0u << 16) | (4u << 20));
    cam_upd32(ana, 0x0100, 0x101u, 0x101u);
    cam_upd32(ana, 0x1100, 0x101u, 0x101u);
    cam_upd32(ana, 0x2008, (0x3fu << 12), 0);
    cam_upd32(ana, 0x2180, (1u << 3), (1u << 3));
    cam_wr32(ana, 0x20f0, 0xf1u);
    cam_wr32(ana, 0x2094, 0xfu);

    cam_upd32(cam_sen0, 0x0d00, 1u, 1u);
    cam_upd32(cam_sen0, 0x0d04, 0x70fu, 8u | (3u << 8));
    cam_upd32(cam_sen0, 0x0d08, (1u << 3) | (1u << 16) | (1u << 17), (1u << 3));
    uint32_t m0 = cam_rd32(cam_sen0, 0x0d00);
    cam_wr32(cam_sen0, 0x0d00, m0 | 0x6u);
    cam_wr32(cam_sen0, 0x0d00, m0 & ~0x6u);
    cam_upd32(cam_sen0, 0x0010, 0x1fu, seninf_idx); /* MUX1_SRC_SEL: 0=SENINF1, 2=SENINF3 */
    cam_upd32(cam_sen0, 0x0e00, 0x9fu, (1u << 7));
    cam_upd32(cam_sen0, 0x0da8, 1u, 1u);

    cam_upd32(cam_senc, 0x0f04, (1u << 7), (1u << 7));
    cam_seninf_cammux_page(w, h, dt);
    cam_upd32(cam_senc, 0x0f04, (1u << 7), 0);
    cam_seninf_cammux_page(w, h, dt);
}

static void
cam_seninf_stop(int port)
{
    const uint32_t seninf_idx = port ? 2u : 0u;
    const uint32_t sen_off = seninf_idx * 0x1000u;
    const vm_offset_t ana = cam_anarx + (port ? 0x8000u : 0x0000u);
    const uint32_t top_bit = 1u << (port ? 1u : 0u);

    cam_upd32(cam_sen0, 0x0d00, 1u, 0);
    cam_upd32(cam_senc, 0x00, (0x7fu << 16) | 0x7fu | (1u << 7), (0x7fu << 16) | 0x7fu);
    cam_wr32(cam_senc, 0x0c, 0x103u);
    cam_wr32(cam_sen0, sen_off + 0x0a00, 0);
    cam_seninf_ana_pwr(ana, 0x0000, 0);
    cam_seninf_ana_pwr(ana, 0x1000, 0);
    cam_upd32(ana, 0x00f0, (1u << 3), 0);
    cam_upd32(cam_sen0, sen_off + 0x0200, 1u, 0);
    cam_upd32(cam_sen0, sen_off + 0x0210, 1u, 0);
    cam_upd32(cam_sen0, 0x0004, top_bit, 0);
    cam_upd32(ana, 0x2000, 0xf01u, 0);
}

/* ---- MT6897 CAMSV1 RAW10 DMA (reference: buntOS 0253) ---- */
static void cam_sv_toggle_db(void)
{
    cam_upd32(cam_sv_b, 0x1b4, (1u << 30), 0);
    cam_upd32(cam_sv_b, 0x1b4, (1u << 30), (1u << 30));
}
static void cam_sv_toggle_tg(void)
{
    cam_upd32(cam_sv_b, 0x14c, (1u << 8), (1u << 8));
    cam_upd32(cam_sv_b, 0x14c, (1u << 8), 0);
}
static void cam_sv_reset_cq(void)
{
    cam_wr32(cam_sv_q, 0x010, 0);
    cam_wr32(cam_sv_q, 0x010, 1u);
    uint64_t end = b_uptime_ms() + 100;
    while (!(cam_rd32(cam_sv_q, 0x010) & 2u) && b_uptime_ms() < end) delay(5);
    cam_wr32(cam_sv_q, 0x010, 0);
}
static int cam_sv_reset(void)
{
    cam_wr32(cam_sv_d, 0x020, 0);
    cam_wr32(cam_sv_d, 0x020, 1u);
    uint64_t end = b_uptime_ms() + 100;
    while (!(cam_rd32(cam_sv_d, 0x020) & 2u) && b_uptime_ms() < end) delay(5);
    if (!(cam_rd32(cam_sv_d, 0x020) & 2u)) return -1;
    cam_wr32(cam_sv_b, 0x07c, 0);
    cam_wr32(cam_sv_b, 0x1d0, 0);
    cam_wr32(cam_sv_b, 0x1d0, 1u);
    cam_wr32(cam_sv_d, 0x020, 0);
    cam_wr32(cam_sv_b, 0x1d0, 0);
    cam_sv_reset_cq();
    cam_upd32(cam_sv_q, 0x100, (1u << 16), (1u << 16));
    cam_upd32(cam_sv_q, 0x130, (1u << 16), (1u << 16));
    cam_upd32(cam_sv_q, 0x130, (1u << 16), 0);
    cam_upd32(cam_sv_q, 0x100, (1u << 16), 0);
    return 0;
}

static void cam_sv_queue_iova(uint64_t iova)
{
    cam_wr32(cam_sv_d, 0x200, (uint32_t)(iova & 0xffffffffu));
    cam_wr32(cam_sv_d, 0x204, (uint32_t)((iova >> 32) & 0xfu));
    cam_wr32(cam_sv_b, 0x540, cam_rd32(cam_sv_b, 0x540) | (1u << 7)); /* RCNT_INC */
}

static int
cam_sv_start(uint32_t w, uint32_t h, uint32_t stride, uint64_t iova)
{
    cam_sv_reset_cq();
    cam_wr32(cam_camsys, 0x058, 0);
    cam_wr32(cam_camsys, 0x058, 3u);
    cam_wr32(cam_camsys, 0x058, 0);

    cam_upd32(cam_sv_b, 0x18c, (1u << 1), (1u << 1));
    cam_upd32(cam_sv_b, 0x148, (1u << 1), 0);
    cam_upd32(cam_sv_b, 0x14c, (1u << 8), 0);
    if (cam_sv_reset()) return -1;

    cam_upd32(cam_sv_b, 0x1b4, (1u << 30), 0);
    cam_upd32(cam_sv_b, 0x140, 0x000f0000u, 0);
    cam_wr32(cam_sv_b, 0x144, 0);
    cam_wr32(cam_sv_b, 0x1b8, 1u);
    cam_wr32(cam_sv_b, 0x344, (1u << 16) | 1u);
    cam_upd32(cam_sv_b, 0x170, (1u << 5), (1u << 5));

    cam_wr32(cam_sv_b, 0x1cc, 1u);
    cam_wr32(cam_sv_b, 0x1c8, 1u);
    cam_wr32(cam_sv_b, 0x548, w << 16);
    cam_wr32(cam_sv_b, 0x54c, h << 16);
    cam_upd32(cam_sv_b, 0x554, (1u << 26) | (1u << 4) | 0xfu, 8u); /* MIPI RAW10 */
    cam_wr32(cam_sv_b, 0x34c, (1u << 8) | (1u << 9));
    cam_wr32(cam_sv_b, 0x35c, (1u << 2));
    cam_upd32(cam_sv_d, 0x210, 0xffff0000u, stride << 16);

    cam_wr32(cam_sv_b, 0x540, (1u << 15)); /* FBC_EN */
    cam_sv_queue_iova(iova);
    cam_wr32(cam_sv_b, 0x040, 1u); /* DMA_EN_TAG0 */
    cam_sv_toggle_db();

    cam_sv_toggle_tg();
    cam_upd32(cam_sv_b, 0x140, (1u << 11), 0);
    cam_upd32(cam_sv_b, 0x140, 1u, 1u);
    cam_upd32(cam_sv_b, 0x148, 1u, 1u);
    return 0;
}

static void
cam_sv_stop(void)
{
    cam_wr32(cam_sv_b, 0x07c, 1u);
    cam_wr32(cam_sv_b, 0x36c, 0);
    cam_wr32(cam_sv_b, 0x364, 0);
    cam_wr32(cam_sv_b, 0x344, 0);
    cam_wr32(cam_sv_b, 0x34c, 0);
    cam_wr32(cam_sv_b, 0x35c, 0);
    for (unsigned i = 0; i < 8; i++) {
        cam_wr32(cam_sv_i, 0x548 + 0x40 * i, 0);
        cam_wr32(cam_sv_i, 0x54c + 0x40 * i, 0);
    }
    cam_upd32(cam_sv_b, 0x140, (1u << 11), (1u << 11));
    cam_upd32(cam_sv_b, 0x148, 1u, 0);
    cam_sv_toggle_tg();
    cam_upd32(cam_sv_b, 0x140, 1u, 0);
    (void)cam_sv_reset();
    cam_wr32(cam_sv_b, 0x040, 0);
    cam_wr32(cam_sv_b, 0x1d4, 0);
    cam_wr32(cam_sv_b, 0x1d8, 0);
    cam_sv_toggle_db();
    cam_wr32(cam_sv_b, 0x540, 0);
}

static int
tbcam_map_all(int need_isp)
{
    if (!cam_topck) cam_topck = ml_io_map(TBCAM_TOPCK_PHYS, 0x1000);
    if (!cam_gpio)  cam_gpio  = ml_io_map(TBCAM_GPIO_PHYS, 0x1000);
    if (!cam_i2c4)  cam_i2c4  = ml_io_map(TBCAM_I2C4_PHYS, 0x1000);
    if (!cam_impen) cam_impen = ml_io_map(TBCAM_IMPEN_PHYS, 0x1000);
    if (!cam_i2c9)  cam_i2c9  = ml_io_map(TBCAM_I2C9_PHYS, 0x1000);
    if (!cam_impes) cam_impes = ml_io_map(TBCAM_IMPES_PHYS, 0x1000);
    if (!cam_topck || !cam_gpio || !cam_i2c4 || !cam_impen || !cam_i2c9 || !cam_impes) return ENOMEM;
    if (need_isp) {
        if (!cam_infra)  cam_infra  = ml_io_map(TBCAM_INFRA_PHYS, 0x1000);
        if (!cam_spm)    cam_spm    = ml_io_map(TBCAM_SPM_PHYS, 0x1000);
        if (!cam_camsys) cam_camsys = ml_io_map(TBCAM_CAMSYS_PHYS, 0x3000);
        if (!cam_sen0)   cam_sen0   = ml_io_map(TBCAM_SENINF0_PHYS, 0x3000);
        if (!cam_senc)   cam_senc   = ml_io_map(TBCAM_SENINFC_PHYS, 0x1000);
        if (!cam_anarx)  cam_anarx  = ml_io_map(TBCAM_ANARX_PHYS, 0x10000);
        if (!cam_sv_b)   cam_sv_b   = ml_io_map(TBCAM_CAMSV_B_PHYS, 0x1000);
        if (!cam_sv_i)   cam_sv_i   = ml_io_map(TBCAM_CAMSV_I_PHYS, 0x1000);
        if (!cam_sv_d)   cam_sv_d   = ml_io_map(TBCAM_CAMSV_D_PHYS, 0x1000);
        if (!cam_sv_q)   cam_sv_q   = ml_io_map(TBCAM_CAMSV_Q_PHYS, 0x1000);
        if (!cam_vcore)  cam_vcore  = ml_io_map(TBCAM_CAMVC_PHYS, 0x1000);
        if (!cam_miommu) cam_miommu = ml_io_map(TBCAM_MIOMMU_PHYS, 0x1000);
        if (!cam_infra || !cam_spm || !cam_camsys || !cam_sen0 || !cam_senc ||
            !cam_anarx || !cam_sv_b || !cam_sv_i || !cam_sv_d ||
            !cam_sv_q || !cam_vcore || !cam_miommu) return ENOMEM;
    }
    return 0;
}

static int
tbcam_ensure_buffers(uint32_t need_bytes)
{
    uint32_t need = (need_bytes + 0xfffffu) & ~0xfffffu;
    if (need < (5u << 20)) need = (5u << 20);
    if (need > (17u << 20)) return ENOMEM;
    if (cam_buf_va[0] && cam_buf_va[1] && cam_buf_cap >= need) return 0;

    for (unsigned b = 0; b < 2; b++) {
        if (cam_buf_va[b]) {
            kmem_free(kernel_map, cam_buf_va[b], cam_buf_cap);
            cam_buf_va[b] = 0;
            cam_buf_pa[b] = 0;
            cam_buf_iova[b] = 0;
        }
    }
    cam_buf_cap = 0;
    for (unsigned b = 0; b < 2; b++) {
        if (kmem_alloc_contig(kernel_map, &cam_buf_va[b], need, PAGE_MASK, 0, 0,
                KMA_KOBJECT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
            for (unsigned j = 0; j < b; j++) {
                kmem_free(kernel_map, cam_buf_va[j], need);
                cam_buf_va[j] = 0; cam_buf_pa[j] = 0;
            }
            return ENOMEM;
        }
        cam_buf_pa[b] = kvtophys(cam_buf_va[b]);
    }
    cam_buf_cap = need;
    return 0;
}

static uint32_t
tbcam_tlb_addr(uint64_t iova)
{
    return (uint32_t)(iova & 0xfffff000ULL) | (uint32_t)((iova >> 32) & 0xfULL);
}

static int
tbcam_miommu_ensure(void)
{
    if (!cam_miommu) {
        cam_miommu = ml_io_map(TBCAM_MIOMMU_PHYS, 0x1000);
        if (!cam_miommu) return ENOMEM;
    }
    if (!cam_iommu_ready) {
        if (!cam_pt_va) {
            if (kmem_alloc_contig(kernel_map, &cam_pt_va, 65536, 0xffff, 0, 0,
                    KMA_KOBJECT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) return ENOMEM;
            cam_pt_pa = kvtophys(cam_pt_va);
            memset((void *)cam_pt_va, 0, 65536);
            cam_cache_civac(cam_pt_va, 65536);
        }
        /* buntOS 0216: initialize ATF-owned protected banks (e.g. VCP bank 1) BEFORE writing TTBR */
        uint64_t sec_r = cam_smc4(0xC2000514ULL, (1ULL << 16) | (4ULL << 8) | 0ULL, 0, 0);
        cam_hyp_en = cam_smc4(0xbb00ffa4ULL, 0, 0, 0);
        uint32_t ttbr = (uint32_t)(cam_pt_pa & 0xfffffff0u) | (uint32_t)((cam_pt_pa >> 32) & 0x7u);
        cam_sv_mmu_048 = cam_rd32(cam_miommu, 0x048);
        cam_sv_mmu_110 = cam_rd32(cam_miommu, 0x110);
        cam_upd32(cam_miommu, 0x110, (1u << 3), (1u << 3)); /* F_MMU_SYNC_INVLDT_EN */
        cam_upd32(cam_miommu, 0x048, (1u << 1) | (1u << 17), 0); /* OUT_ORDER_WR_EN */
        cam_wr32(cam_miommu, 0x000, ttbr);
        uint32_t rb = cam_rd32(cam_miommu, 0x000);
        cam_wr32(cam_miommu, 0x02c, 3u);
        cam_wr32(cam_miommu, 0x020, 2u); /* F_ALL_INVLD */
        cam_iommu_ready = 1;
        printf("tb375fc-cam: mdp_iommu ready hyp=%llu sec=%lld pt=0x%llx rb=0x%x lk048=0x%x lk110=0x%x\n",
            (unsigned long long)cam_hyp_en, (long long)sec_r,
            (unsigned long long)cam_pt_pa, rb, cam_sv_mmu_048, cam_sv_mmu_110);
    }
    return 0;
}

static int
tbcam_miommu_map_sections(uint64_t iova_1m, uint64_t pa_1m, unsigned count_1m)
{
    int err = tbcam_miommu_ensure();
    if (err) return err;
    uint32_t *l1 = (uint32_t *)cam_pt_va;
    uint32_t slot = (uint32_t)(iova_1m >> 20);
    if (slot + count_1m > 16384u) return EINVAL;
    uint64_t base_1m = pa_1m & ~0xfffffULL;
    for (unsigned i = 0; i < count_1m; i++) {
        uint64_t p = base_1m + ((uint64_t)i << 20);
        uint32_t pte = (uint32_t)(p & 0xfff00000u) | (1u << 19) | 0x2u;
        if (p & (1ULL << 32)) pte |= (1u << 9);
        if (p & (1ULL << 33)) pte |= (1u << 4);
        if (p & (1ULL << 34)) pte |= (1u << 5);
        l1[slot + i] = pte;
    }
    cam_cache_civac(cam_pt_va + (vm_offset_t)slot * 4u, count_1m * 4u + 64u);
    uint64_t start_iova = (uint64_t)slot << 20;
    uint64_t end_iova = start_iova + ((uint64_t)count_1m << 20) - 1ULL;
    uint64_t inv = (cam_hyp_en == 1)
        ? cam_smc4(0xbb00ffa7ULL, (uint64_t)tbcam_tlb_addr(start_iova), (uint64_t)tbcam_tlb_addr(end_iova), 0)
        : 0;
    cam_wr32(cam_miommu, 0x02c, 3u);
    cam_wr32(cam_miommu, 0x020, 2u); /* F_ALL_INVLD */
    if (inv) {
        printf("tb375fc-cam: mdp_iommu hyp-inv iova=0x%llx+%uM err=%lld\n",
            (unsigned long long)start_iova, count_1m, (long long)inv);
    }
    return 0;
}

static int
tbcam_setup_mdp_iommu(void)
{
    int err = tbcam_miommu_ensure();
    if (err) return err;
    unsigned nsec = (cam_buf_cap >> 20) + 1u; /* +1 for unaligned PA within 1 MiB */
    if (nsec > 18u) nsec = 18u;
    for (unsigned b = 0; b < 2; b++) {
        if (!cam_buf_pa[b]) continue;
        /* Slot 64 (0x04000000) & Slot 84 (0x05400000), strictly below VCP 0x08000000 */
        uint64_t slot_iova = (uint64_t)(64u + b * 20u) << 20;
        if (cam_buf_iova[b] == 0) {
            err = tbcam_miommu_map_sections(slot_iova, cam_buf_pa[b], nsec);
            if (err) return err;
            cam_buf_iova[b] = slot_iova + (cam_buf_pa[b] & 0xfffffULL);
        }
    }
    return 0;
}

static int
tbcam_stream_start_locked(uint32_t sensor, uint32_t full_res, int testpat)
{
    if (cam_streaming) return 0;
    if (tb_stopping) return EBUSY;
    const struct tbcam_mode_info *m = tbcam_mode_for(sensor, full_res);
    cam_active_sensor = m->sensor;
    cam_active_full = m->full_res;

    int err = tbcam_map_all(1);
    if (err) return err;
    err = tbcam_ensure_buffers(m->frame_bytes);
    if (err) return err;

    if (cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VSIM2_EN, 0, &cam_sv_vsim2_en) ||
        cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VSIM2_VOSEL, 0, &cam_sv_vsim2_vosel)) return EIO;
    cam_sv_imp_en = cam_rd32(cam_impen, 0xe00);
    cam_sv_imp_es = cam_rd32(cam_impes, 0xe00);
    cam_sv_cfg8 = cam_rd32(cam_topck, TBCAM_CLK_CFG_8);
    cam_sv_cfg21 = cam_rd32(cam_topck, TBCAM_CLK_CFG_21);

    uint8_t vosel = (uint8_t)((cam_sv_vsim2_vosel & 0xf0u) | TBCAM_VSIM2_1V8);
    uint8_t en = (uint8_t)((cam_sv_vsim2_en & ~0x02u) | 0x01u);
    (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VSIM2_VOSEL, 1, &vosel);
    (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VSIM2_EN, 1, &en);
    IOSleep(2);

    /* Enable TOPCKGEN clocks: SENINF=312MHz, SENINF1=312MHz, CAM=312MHz, CAMTM=208MHz */
    cam_wr32(cam_topck, TBCAM_CLK_CFG_8 + 8, (0xfu << 8) | (1u << 15) | (0xfu << 16) | (1u << 23));
    cam_wr32(cam_topck, TBCAM_CLK_CFG_8 + 4, (2u << 8) | (2u << 16));
    cam_wr32(cam_topck, TBCAM_CLK_UPD1, (1u << 2) | (1u << 3));
    cam_wr32(cam_topck, TBCAM_CLK_CFG_21 + 8, 0xfu | (1u << 7) | (0x7u << 8) | (1u << 15));
    cam_wr32(cam_topck, TBCAM_CLK_CFG_21 + 4, 9u | (1u << 8));
    cam_wr32(cam_topck, TBCAM_CLK_UPD2, (1u << 22) | (1u << 23));

    /* Power on SPM domains */
    cam_spm_pd(0xe84, 1, 0, "cam-vcore");
    cam_upd32(cam_vcore, 0x2c, (1u << 1), (1u << 1));
    cam_bp_clr(0x228, 0x22c, (1u << 5));
    cam_bp_clr(0x268, 0x26c, (1u << 12));
    cam_bp_clr(0x008, 0x00c, (1u << 27));
    cam_bp_clr(0x1e8, 0x1ec, (1u << 17) | (1u << 27) | (1u << 31));
    cam_bp_clr(0x208, 0x20c, (1u << 19));

    cam_spm_pd(0xe68, 1, 1, "cam-main");
    cam_wr32(cam_camsys, 0x08, 0x000f0e1fu);
    cam_wr32(cam_camsys, 0x54, 0x21u);
    cam_bp_clr(0x1e8, 0x1ec, (1u << 30));
    cam_bp_clr(0x228, 0x22c, (1u << 4));

    cam_spm_pd(0xef4, 1, 0, "csi-rx");

    err = tbcam_setup_mdp_iommu();
    if (err) { cam_streaming = 1; return err; }

    /* Keep inactive sensor held in reset while powering active sensor (AVDD/DOVDD shared) */
    cam_gpio_set_out(TBCAM_PIN_RST_R, 0);
    cam_gpio_set_out(TBCAM_PIN_RST_F, 0);

    int wr = 0;
    if (m->sensor == TBCAM_SENSOR_REAR) {
        /* Power on Rear OV13B10 (i2c-4 @ 0x36, CSI port 1) */
        cam_gpio_set_out(TBCAM_PIN_DVDD_F, 0);
        cam_wr32(cam_topck, TBCAM_CLK_CFG_3 + 8, (0xfu << 16) | (1u << 23));
        cam_wr32(cam_topck, TBCAM_CLK_CFG_3 + 4, (5u << 16));
        cam_wr32(cam_topck, TBCAM_CLK_UPD0, (1u << 14));
        cam_gpio_set_mode(TBCAM_PIN_MCLK_R, 1);
        IOSleep(2);
        cam_gpio_set_out(TBCAM_PIN_AVDD, 1);
        IOSleep(2);
        cam_gpio_set_out(TBCAM_PIN_DVDD_R, 1);
        IOSleep(5);
        cam_gpio_set_out(TBCAM_PIN_RST_R, 1);
        IOSleep(10);
        cam_wr32(cam_impen, 0xe04, (1u << 1));

        uint8_t rbuf[3] = { 0 };
        uint32_t rid = 0;
        if (cam_i2c_rd16(cam_i2c4, 0x36, 0x300a, rbuf, 3) == 0)
            rid = ((uint32_t)rbuf[0] << 16) | ((uint32_t)rbuf[1] << 8) | rbuf[2];
        if (rid != 0x560d42) {
            printf("tb375fc-cam: stream start failed, OV13B10 id=0x%06x\n", rid);
            cam_streaming = 1;
            return EIO;
        }
        wr = cam_i2c_wr16_8(cam_i2c4, 0x36, 0x0103, 0x01); /* SW reset */
        IOSleep(5);
        if (!wr) wr = cam_i2c_wr_tbl(cam_i2c4, 0x36, ov13b10_init_tbl, sizeof(ov13b10_init_tbl)/sizeof(ov13b10_init_tbl[0]));
        if (!wr) {
            if (m->full_res)
                wr = cam_i2c_wr_tbl(cam_i2c4, 0x36, ov13b10_4208_tbl, sizeof(ov13b10_4208_tbl)/sizeof(ov13b10_4208_tbl[0]));
            else
                wr = cam_i2c_wr_tbl(cam_i2c4, 0x36, ov13b10_2104_tbl, sizeof(ov13b10_2104_tbl)/sizeof(ov13b10_2104_tbl[0]));
        }
        if (!wr && testpat) wr = cam_i2c_wr16_8(cam_i2c4, 0x36, 0x5080, 0x80); /* color bar */
        if (wr) { cam_streaming = 1; return EIO; }
        if (!cam_eeprom_rear_ok && cam_read_eeprom(cam_i2c4, cam_eeprom_rear, "Rear(OV13B10)", &cam_rear_af_inf, &cam_rear_af_macro) == 0)
            cam_eeprom_rear_ok = 1;
        cam_exp_lines = m->def_exp;
        cam_gain = 1024u;
        cam_vts = m->vts_min;
        if (!testpat) cam_ov13b10_apply_exp(cam_exp_lines, cam_gain, cam_vts);

        /* Power on Rear VCM AFVDD (MT6368 VIBR 2.8V) and initialize GT9772B@0x0c on i2c-4 */
        cam_vcm_ok = 0;
        cam_vibr_on = 0;
        if (cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VIBR_EN, 0, &cam_sv_vibr_en) == 0 &&
            cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VIBR_VOSEL, 0, &cam_sv_vibr_vosel) == 0) {
            uint8_t v_sel = (uint8_t)((cam_sv_vibr_vosel & 0xf0u) | TBCAM_VIBR_2V8);
            uint8_t v_en = (uint8_t)((cam_sv_vibr_en & ~0x02u) | 0x01u);
            (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VIBR_VOSEL, 1, &v_sel);
            (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VIBR_EN, 1, &v_en);
            cam_vibr_on = 1;
            IOSleep(5);
            uint8_t vcm_id = 0;
            if (cam_i2c_rd8(cam_i2c4, TBCAM_VCM_ADDR, 0x00, &vcm_id) == 0) {
                (void)cam_i2c_wr8_8(cam_i2c4, TBCAM_VCM_ADDR, 0xed, 0xab); /* advance mode */
                cam_focus_pos = 0;
                cam_vcm_ok = 1;
                uint32_t neutral = (cam_rear_af_inf > 0 && cam_rear_af_macro > cam_rear_af_inf)
                    ? (((uint32_t)cam_rear_af_inf + (uint32_t)cam_rear_af_macro) / 2u) : 320u;
                cam_vcm_ramp_to(neutral, 64u); /* gentle move to calibrated neutral focus */
                printf("tb375fc-cam: Rear VCM GT9772B@0x0c ready id=0x%02x pos=%u (cal inf=%u mac=%u)\n",
                    vcm_id, cam_focus_pos, cam_rear_af_inf, cam_rear_af_macro);
            }
        }
    } else {
        /* Power on Front SC820CS (i2c-9 @ 0x36, CSI port 0) */
        cam_gpio_set_out(TBCAM_PIN_DVDD_R, 0);
        cam_wr32(cam_topck, TBCAM_CLK_CFG_4 + 8, 0xfu | (1u << 7));
        cam_wr32(cam_topck, TBCAM_CLK_CFG_4 + 4, 5u);
        cam_wr32(cam_topck, TBCAM_CLK_UPD0, (1u << 16));
        cam_gpio_set_mode(TBCAM_PIN_MCLK_F, 1);
        IOSleep(5);
        cam_gpio_set_out(TBCAM_PIN_DVDD_F, 1);
        IOSleep(9);
        cam_gpio_set_out(TBCAM_PIN_AVDD, 1);
        IOSleep(5);
        cam_gpio_set_out(TBCAM_PIN_RST_F, 1);
        IOSleep(5);
        cam_wr32(cam_impes, 0xe04, (1u << 1));

        uint8_t fbuf[2] = { 0 };
        uint32_t fid = 0;
        if (cam_i2c_rd16(cam_i2c9, 0x36, 0x3107, fbuf, 2) == 0) fid = ((uint32_t)fbuf[0] << 8) | fbuf[1];
        if (fid != 0xd154) {
            printf("tb375fc-cam: stream start failed, SC820CS id=0x%04x\n", fid);
            cam_streaming = 1;
            return EIO;
        }
        wr = cam_i2c_wr_tbl(cam_i2c9, 0x36, sc820cs_init_tbl, sizeof(sc820cs_init_tbl)/sizeof(sc820cs_init_tbl[0]));
        if (!wr) {
            if (m->full_res)
                wr = cam_i2c_wr_tbl(cam_i2c9, 0x36, sc820cs_3264_tbl, sizeof(sc820cs_3264_tbl)/sizeof(sc820cs_3264_tbl[0]));
            else
                wr = cam_i2c_wr_tbl(cam_i2c9, 0x36, sc820cs_1632_tbl, sizeof(sc820cs_1632_tbl)/sizeof(sc820cs_1632_tbl[0]));
        }
        if (!wr && testpat) wr = cam_i2c_wr_tbl(cam_i2c9, 0x36, sc820cs_testpat_tbl, sizeof(sc820cs_testpat_tbl)/sizeof(sc820cs_testpat_tbl[0]));
        if (wr) { cam_streaming = 1; return EIO; }
        if (!cam_eeprom_front_ok && cam_read_eeprom(cam_i2c9, cam_eeprom_front, "Front(SC820CS)", NULL, NULL) == 0)
            cam_eeprom_front_ok = 1;
        cam_exp_lines = m->def_exp;
        cam_gain = 1024u;
        cam_vts = m->vts_min;
        if (!testpat) cam_sc820cs_apply_exp(cam_exp_lines, cam_gain, cam_vts);
    }

    cam_seninf_start(m->csi_port, m->width, m->height);
    if (cam_sv_start(m->width, m->height, m->stride, cam_buf_iova[0])) {
        cam_seninf_stop(m->csi_port);
        cam_streaming = 1;
        return EIO;
    }
    cam_cur_buf = 0;
    cam_last_wcnt = (cam_rd32(cam_sv_i, 0x544) >> 8) & 0xffu;
    cam_seq = 0;
    cam_exp_dirty = 0;
    cam_last_frame_bytes = m->frame_bytes;
    (void)cam_i2c_wr16_8((m->sensor == TBCAM_SENSOR_REAR) ? cam_i2c4 : cam_i2c9, 0x36, 0x0100, 0x01); /* STREAM ON */
    cam_streaming = 1;
    printf("tb375fc-cam: %s streaming ON (%ux%u RAW10, port=%d, testpat=%d, sensor=%u)\n",
        (m->sensor == TBCAM_SENSOR_REAR) ? "OV13B10" : "SC820CS",
        m->width, m->height, m->csi_port, testpat, m->sensor);
    return 0;
}

static void
tbcam_stream_stop_locked(void)
{
    if (!cam_streaming) return;
    const struct tbcam_mode_info *m = tbcam_mode_for(cam_active_sensor, cam_active_full);
    (void)cam_i2c_wr16_8((m->sensor == TBCAM_SENSOR_REAR) ? cam_i2c4 : cam_i2c9, 0x36, 0x0100, 0x00);
    IOSleep(5);
    cam_sv_stop();
    cam_seninf_stop(m->csi_port);

    if (m->sensor == TBCAM_SENSOR_REAR) {
        if (cam_vcm_ok) {
            cam_vcm_ramp_to(0u, 64u);
            cam_vcm_ok = 0;
        }
        if (cam_vibr_on) {
            (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VIBR_EN, 1, &cam_sv_vibr_en);
            (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VIBR_VOSEL, 1, &cam_sv_vibr_vosel);
            cam_vibr_on = 0;
        }
        cam_gpio_set_out(TBCAM_PIN_RST_R, 0);
        cam_gpio_set_mode(TBCAM_PIN_MCLK_R, 0);
        cam_wr32(cam_topck, TBCAM_CLK_CFG_3 + 4, (1u << 23));
        cam_wr32(cam_topck, TBCAM_CLK_UPD0, (1u << 14));
        cam_gpio_set_out(TBCAM_PIN_DVDD_R, 0);
        cam_gpio_set_out(TBCAM_PIN_AVDD, 0);
        if (cam_sv_imp_en & (1u << 1)) cam_wr32(cam_impen, 0xe08, (1u << 1));
    } else {
        cam_gpio_set_out(TBCAM_PIN_RST_F, 0);
        cam_gpio_set_mode(TBCAM_PIN_MCLK_F, 0);
        cam_wr32(cam_topck, TBCAM_CLK_CFG_4 + 4, (1u << 7));
        cam_wr32(cam_topck, TBCAM_CLK_UPD0, (1u << 16));
        cam_gpio_set_out(TBCAM_PIN_AVDD, 0);
        cam_gpio_set_out(TBCAM_PIN_DVDD_F, 0);
        if (cam_sv_imp_es & (1u << 1)) cam_wr32(cam_impes, 0xe08, (1u << 1));
    }

    cam_spm_pd(0xef4, 0, 0, "csi-rx");
    cam_bp_set(0x1e4, 0x1ec, (1u << 30));
    cam_bp_set(0x224, 0x22c, (1u << 4));
    cam_wr32(cam_camsys, 0x50, 0x21u);
    cam_wr32(cam_camsys, 0x04, 0x000f0e1fu);
    cam_spm_pd(0xe68, 0, 1, "cam-main");

    cam_bp_set(0x204, 0x20c, (1u << 19));
    cam_bp_set(0x1e4, 0x1ec, (1u << 17) | (1u << 27) | (1u << 31));
    cam_bp_set(0x004, 0x00c, (1u << 27));
    cam_bp_set(0x264, 0x26c, (1u << 12));
    cam_bp_set(0x224, 0x22c, (1u << 5));
    cam_upd32(cam_vcore, 0x2c, (1u << 1), 0);
    cam_spm_pd(0xe84, 0, 0, "cam-vcore");

    if (cam_sv_cfg8 & (1u << 15)) { cam_wr32(cam_topck, TBCAM_CLK_CFG_8 + 4, (1u << 15)); cam_wr32(cam_topck, TBCAM_CLK_UPD1, (1u << 2)); }
    if (cam_sv_cfg8 & (1u << 23)) { cam_wr32(cam_topck, TBCAM_CLK_CFG_8 + 4, (1u << 23)); cam_wr32(cam_topck, TBCAM_CLK_UPD1, (1u << 3)); }
    if (cam_sv_cfg21 & (1u << 7)) { cam_wr32(cam_topck, TBCAM_CLK_CFG_21 + 4, (1u << 7)); cam_wr32(cam_topck, TBCAM_CLK_UPD2, (1u << 22)); }
    if (cam_sv_cfg21 & (1u << 15)) { cam_wr32(cam_topck, TBCAM_CLK_CFG_21 + 4, (1u << 15)); cam_wr32(cam_topck, TBCAM_CLK_UPD2, (1u << 23)); }

    (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VSIM2_EN, 1, &cam_sv_vsim2_en);
    (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VSIM2_VOSEL, 1, &cam_sv_vsim2_vosel);

    cam_streaming = 0;
    printf("tb375fc-cam: %s streaming OFF (frames=%llu, total=%llu)\n",
        (m->sensor == TBCAM_SENSOR_REAR) ? "OV13B10" : "SC820CS",
        (unsigned long long)cam_seq, (unsigned long long)cam_total_frames);
}

static void
tbcam_fill_hdr(struct tbcam_frame_hdr *hdr, const struct tbcam_mode_info *m, uint64_t seq, uint64_t ts)
{
    memset(hdr, 0, sizeof(*hdr));
    memcpy(hdr->magic, TBCAM_MAGIC, 8);
    hdr->header_bytes = sizeof(*hdr);
    hdr->width = m->width;
    hdr->height = m->height;
    hdr->stride = m->stride;
    hdr->format = 1u;
    hdr->bayer = m->bayer;
    hdr->black = m->black;
    hdr->sequence = seq;
    hdr->time = ts;
    hdr->exposure_lines = cam_exp_lines;
    hdr->line_ns = m->line_ns;
    hdr->gain = cam_gain;
    hdr->gain_unity = m->gain_unity;
    hdr->gain_max = m->gain_max;
    hdr->frame_lines = cam_vts;
    hdr->frame_lines_min = m->vts_min;
    hdr->frame_lines_max = m->vts_max;
    hdr->margin = m->margin;
    hdr->sensor = m->sensor;
    hdr->focus = (m->sensor == TBCAM_SENSOR_REAR && cam_vcm_ok) ? cam_focus_pos : TBCAM_NO_FOCUS;
}

/* ---- /dev/hakios-camera char device (RWFRAME1) ---- */
static int
tbcam_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
    if (tb_stopping) return ENXIO;
    lck_mtx_lock(cam_lock);
    cam_open_cnt++;
    int err = 0;
    if (cam_open_cnt == 1) {
        err = tbcam_stream_start_locked(cam_cur_sensor, cam_cur_full, 0);
        if (err) {
            tbcam_stream_stop_locked();
            cam_open_cnt--;
        }
    }
    lck_mtx_unlock(cam_lock);
    return err;
}

static int
tbcam_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
    lck_mtx_lock(cam_lock);
    if (cam_open_cnt > 0) cam_open_cnt--;
    if (cam_open_cnt == 0) tbcam_stream_stop_locked();
    lck_mtx_unlock(cam_lock);
    return 0;
}

static int
tbcam_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
    user_ssize_t resid = uio_resid(uio);
    if (resid < (user_ssize_t)sizeof(struct tbcam_frame_hdr)) return EINVAL;

    lck_mtx_lock(cam_lock);
    if (!cam_streaming || tb_stopping) {
        lck_mtx_unlock(cam_lock);
        return EIO;
    }

    const struct tbcam_mode_info *m = tbcam_mode_for(cam_active_sensor, cam_active_full);

    /* Header-only probe: return metadata immediately so worker() learns frame size & active sensor */
    if (resid == (user_ssize_t)sizeof(struct tbcam_frame_hdr)) {
        struct tbcam_frame_hdr hdr;
        tbcam_fill_hdr(&hdr, m, cam_seq + 1, mach_absolute_time());
        lck_mtx_unlock(cam_lock);
        return uiomove((caddr_t)&hdr, (int)sizeof(hdr), uio);
    }

    /* Wait for CAMSV1 FBC1_WCNT to advance (max 1000 ms) */
    uint64_t deadline = b_uptime_ms() + 1000;
    uint32_t wcnt = cam_last_wcnt;
    uint32_t start_sensor = cam_active_sensor;
    uint32_t start_full = cam_active_full;
    while (cam_streaming && !tb_stopping && cam_active_sensor == start_sensor && cam_active_full == start_full) {
        wcnt = (cam_rd32(cam_sv_i, 0x544) >> 8) & 0xffu;
        if (wcnt != cam_last_wcnt) break;
        if (b_uptime_ms() >= deadline) {
            lck_mtx_unlock(cam_lock);
            return EAGAIN;
        }
        lck_mtx_unlock(cam_lock);
        IOSleep(2);
        lck_mtx_lock(cam_lock);
    }
    if (!cam_streaming || tb_stopping) {
        lck_mtx_unlock(cam_lock);
        return EIO;
    }
    if (cam_active_sensor != start_sensor || cam_active_full != start_full) {
        lck_mtx_unlock(cam_lock);
        return EAGAIN;
    }

    m = tbcam_mode_for(cam_active_sensor, cam_active_full);
    uint64_t ts = mach_absolute_time();
    cam_last_wcnt = wcnt;
    int done_idx = cam_cur_buf;
    int next_idx = 1 - done_idx;
    cam_cur_buf = next_idx;
    cam_seq++;
    cam_total_frames++;

    if (cam_exp_dirty) {
        cam_exp_dirty = 0;
        cam_apply_exp(m->sensor, cam_pend_lines, cam_pend_gain, cam_pend_vts);
    }
    cam_sv_queue_iova(cam_buf_iova[next_idx]);

    struct tbcam_frame_hdr hdr;
    tbcam_fill_hdr(&hdr, m, cam_seq, ts);
    uint32_t fbytes = m->frame_bytes;
    vm_offset_t src_va = cam_buf_va[done_idx];
    lck_mtx_unlock(cam_lock);

    cam_cache_civac(src_va, fbytes);
    int err = uiomove((caddr_t)&hdr, (int)sizeof(hdr), uio);
    if (!err) {
        int want = (int)uio_resid(uio);
        if (want > (int)fbytes) want = (int)fbytes;
        if (want > 0) err = uiomove((caddr_t)src_va, want, uio);
    }
    if (cam_seq == 1 || (cam_seq % 150) == 0) {
        printf("tb375fc-cam: dev frame #%llu %s %ux%u exp=%u gain=%u vts=%u\n",
            (unsigned long long)cam_seq, (hdr.sensor == TBCAM_SENSOR_REAR) ? "OV13B10" : "SC820CS",
            hdr.width, hdr.height, hdr.exposure_lines, hdr.gain, hdr.frame_lines);
    }
    return err;
}

static int
tbcam_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
    struct tbcam_command cmd;
    if (uio_resid(uio) < (user_ssize_t)sizeof(cmd)) return EINVAL;
    int err = uiomove((caddr_t)&cmd, (int)sizeof(cmd), uio);
    if (err) return err;

    lck_mtx_lock(cam_lock);
    if (cmd.command == TBCAM_CMD_EXPOSURE) {
        const struct tbcam_mode_info *m = tbcam_mode_for(cam_active_sensor, cam_active_full);
        cam_pend_lines = cmd.a;
        cam_pend_gain = cmd.b;
        cam_pend_vts = cmd.c ? cmd.c : m->vts_min;
        cam_exp_dirty = 1;
    } else if (cmd.command == TBCAM_CMD_FOCUS) {
        if (cam_streaming && cam_active_sensor == TBCAM_SENSOR_REAR && cam_vcm_ok) {
            cam_vcm_ramp_to(cmd.a, 64u);
        }
    } else if (cmd.command == TBCAM_CMD_SENSOR) {
        uint32_t target = (cmd.a == TBCAM_SENSOR_FRONT) ? TBCAM_SENSOR_FRONT : TBCAM_SENSOR_REAR;
        uint32_t target_full = (cmd.b == 1u) ? 1u : 0u; /* b=1: full-res 13MP/8MP, b=0/~0: binned */
        printf("tb375fc-cam: sensor switch %u(full=%u) -> %u(full=%u) (%s)\n",
            cam_cur_sensor, cam_cur_full, target, target_full,
            (target == TBCAM_SENSOR_REAR) ? "OV13B10 Rear" : "SC820CS Front");
        cam_cur_sensor = target;
        cam_cur_full = target_full;
        if (cam_streaming && (cam_active_sensor != target || cam_active_full != target_full)) {
            tbcam_stream_stop_locked();
            IOSleep(5);
            err = tbcam_stream_start_locked(target, target_full, 0);
            if (err) tbcam_stream_stop_locked();
        }
    }
    lck_mtx_unlock(cam_lock);
    return err;
}

static const struct cdevsw tbcam_cdevsw = {
    .d_open = tbcam_open, .d_close = tbcam_close, .d_read = tbcam_read, .d_write = tbcam_write,
    .d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
    .d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

/* ---- Diagnostic sysctls (kern.tbcam_probe=1..5, kern.tbcam_status, kern.tbcam_frame) ---- */
static int
tbcam_run_probe(int mode)
{
    if (tb_stopping) return EBUSY;
    lck_mtx_lock(cam_lock);
    if (cam_streaming) {
        lck_mtx_unlock(cam_lock);
        return EBUSY;
    }
    int err = tbcam_map_all(mode >= 2);
    if (err) { lck_mtx_unlock(cam_lock); return err; }

    printf("tb375fc-cam: probe #%u mode=%d\n", ++cam_probes, mode);

    if (mode == 1) {
        uint8_t vsim2_en_lk = 0, vsim2_vosel_lk = 0;
        if (cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VSIM2_EN, 0, &vsim2_en_lk) ||
            cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VSIM2_VOSEL, 0, &vsim2_vosel_lk)) {
            lck_mtx_unlock(cam_lock);
            return EIO;
        }
        uint32_t imp_en_lk = cam_rd32(cam_impen, 0xe00);
        uint32_t imp_es_lk = cam_rd32(cam_impes, 0xe00);
        uint8_t vosel = (uint8_t)((vsim2_vosel_lk & 0xf0u) | TBCAM_VSIM2_1V8);
        uint8_t en = (uint8_t)((vsim2_en_lk & ~0x02u) | 0x01u);
        (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VSIM2_VOSEL, 1, &vosel);
        (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VSIM2_EN, 1, &en);
        IOSleep(2);

        uint32_t rear_id = 0, front_id = 0;
        uint8_t vcm_id = 0, vibr_en_lk = 0, vibr_vosel_lk = 0;
        cam_gpio_set_out(TBCAM_PIN_RST_R, 0);
        cam_gpio_set_out(TBCAM_PIN_AVDD, 1);
        cam_gpio_set_out(TBCAM_PIN_DVDD_R, 1);
        int vibr_ok = (cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VIBR_EN, 0, &vibr_en_lk) == 0 &&
                       cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VIBR_VOSEL, 0, &vibr_vosel_lk) == 0);
        if (vibr_ok) {
            uint8_t vs = (uint8_t)((vibr_vosel_lk & 0xf0u) | TBCAM_VIBR_2V8);
            uint8_t ve = (uint8_t)((vibr_en_lk & ~0x02u) | 0x01u);
            (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VIBR_VOSEL, 1, &vs);
            (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VIBR_EN, 1, &ve);
        }
        IOSleep(2);
        cam_wr32(cam_topck, TBCAM_CLK_CFG_3 + 8, (0xfu << 16) | (1u << 23));
        cam_wr32(cam_topck, TBCAM_CLK_CFG_3 + 4, (5u << 16));
        cam_wr32(cam_topck, TBCAM_CLK_UPD0, (1u << 14));
        cam_gpio_set_mode(TBCAM_PIN_MCLK_R, 1);
        IOSleep(5);
        cam_gpio_set_out(TBCAM_PIN_RST_R, 1);
        IOSleep(10);
        cam_wr32(cam_impen, 0xe04, (1u << 1));
        uint8_t rbuf[3] = { 0 };
        if (cam_i2c_rd16(cam_i2c4, 0x36, 0x300a, rbuf, 3) == 0)
            rear_id = ((uint32_t)rbuf[0] << 16) | ((uint32_t)rbuf[1] << 8) | rbuf[2];
        (void)cam_i2c_rd8(cam_i2c4, TBCAM_VCM_ADDR, 0x00, &vcm_id);
        if (cam_read_eeprom(cam_i2c4, cam_eeprom_rear, "Rear(OV13B10)", &cam_rear_af_inf, &cam_rear_af_macro) == 0)
            cam_eeprom_rear_ok = 1;
        if (vibr_ok) {
            (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VIBR_EN, 1, &vibr_en_lk);
            (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VIBR_VOSEL, 1, &vibr_vosel_lk);
        }
        cam_gpio_set_out(TBCAM_PIN_RST_R, 0);
        cam_gpio_set_mode(TBCAM_PIN_MCLK_R, 0);
        cam_wr32(cam_topck, TBCAM_CLK_CFG_3 + 4, (1u << 23));
        cam_wr32(cam_topck, TBCAM_CLK_UPD0, (1u << 14));
        cam_gpio_set_out(TBCAM_PIN_DVDD_R, 0);
        cam_gpio_set_out(TBCAM_PIN_AVDD, 0);
        if (imp_en_lk & (1u << 1)) cam_wr32(cam_impen, 0xe08, (1u << 1));
        IOSleep(5);

        cam_gpio_set_out(TBCAM_PIN_RST_F, 0);
        cam_wr32(cam_topck, TBCAM_CLK_CFG_4 + 8, 0xfu | (1u << 7));
        cam_wr32(cam_topck, TBCAM_CLK_CFG_4 + 4, 5u);
        cam_wr32(cam_topck, TBCAM_CLK_UPD0, (1u << 16));
        cam_gpio_set_mode(TBCAM_PIN_MCLK_F, 1);
        IOSleep(5);
        cam_gpio_set_out(TBCAM_PIN_DVDD_F, 1);
        IOSleep(9);
        cam_gpio_set_out(TBCAM_PIN_AVDD, 1);
        IOSleep(5);
        cam_gpio_set_out(TBCAM_PIN_RST_F, 1);
        IOSleep(5);
        cam_wr32(cam_impes, 0xe04, (1u << 1));
        uint8_t fbuf[2] = { 0 };
        if (cam_i2c_rd16(cam_i2c9, 0x36, 0x3107, fbuf, 2) == 0)
            front_id = ((uint32_t)fbuf[0] << 8) | fbuf[1];
        if (cam_read_eeprom(cam_i2c9, cam_eeprom_front, "Front(SC820CS)", NULL, NULL) == 0)
            cam_eeprom_front_ok = 1;
        cam_gpio_set_out(TBCAM_PIN_RST_F, 0);
        cam_gpio_set_mode(TBCAM_PIN_MCLK_F, 0);
        cam_wr32(cam_topck, TBCAM_CLK_CFG_4 + 4, (1u << 7));
        cam_wr32(cam_topck, TBCAM_CLK_UPD0, (1u << 16));
        cam_gpio_set_out(TBCAM_PIN_AVDD, 0);
        cam_gpio_set_out(TBCAM_PIN_DVDD_F, 0);
        if (imp_es_lk & (1u << 1)) cam_wr32(cam_impes, 0xe08, (1u << 1));

        (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VSIM2_EN, 1, &vsim2_en_lk);
        (void)cam_spmi_xfer(TBCAM_VSIM2_SID, TBCAM_VSIM2_VOSEL, 1, &vsim2_vosel_lk);

        snprintf(cam_status, sizeof(cam_status),
            "mode=1 rear(ov13b10@0x36)=0x%06x vcm(gt9772b@0x0c)=0x%02x front(sc820cs@0x36)=0x%04x eep=%d/%d af=%u/%u restored=1",
            rear_id, vcm_id, front_id, cam_eeprom_rear_ok, cam_eeprom_front_ok, cam_rear_af_inf, cam_rear_af_macro);
        printf("tb375fc-cam: %s\n", cam_status);
        lck_mtx_unlock(cam_lock);
        return 0;
    }

    uint32_t sensor = (mode == 4 || mode == 5 || mode == 8 || mode == 9) ? TBCAM_SENSOR_REAR : TBCAM_SENSOR_FRONT;
    uint32_t full_res = (mode >= 6) ? 1u : 0u;
    int testpat = (mode == 3 || mode == 5 || mode == 7 || mode == 9);
    const struct tbcam_mode_info *m = tbcam_mode_for(sensor, full_res);

    err = tbcam_ensure_buffers(m->frame_bytes);
    if (err) { lck_mtx_unlock(cam_lock); return err; }
    memset((void *)cam_buf_va[0], 0xa5, m->frame_bytes);
    cam_cache_civac(cam_buf_va[0], m->frame_bytes);

    err = tbcam_stream_start_locked(sensor, full_res, testpat);
    if (!err) {
        uint32_t wcnt = 0, mux_sz = 0, sv_err = 0, pkt = 0;
        const vm_offset_t ana = cam_anarx + (m->csi_port ? 0x8000u : 0x0000u);
        for (unsigned ms = 0; ms < 600; ms += 10) {
            IOSleep(10);
            pkt = cam_rd32(ana, 0x50e4);
            mux_sz = cam_rd32(cam_sen0, 0x0d30);
            wcnt = (((cam_rd32(cam_sv_i, 0x544) >> 8) & 0xffu) - cam_last_wcnt) & 0xffu;
            sv_err = cam_rd32(cam_sv_i, 0x350);
            if (wcnt > 0 && ms >= 80) break;
        }
        tbcam_stream_stop_locked();
        cam_cache_civac(cam_buf_va[0], m->frame_bytes);
        const uint8_t *p = (const uint8_t *)cam_buf_va[0];
        uint32_t changed = 0, minp = 1023, maxp = 0;
        for (uint32_t i = 0; i < m->frame_bytes; i++) if (p[i] != 0xa5) changed++;
        for (uint32_t y = 0; y < m->height; y += 8) {
            const uint8_t *row = p + y * m->stride;
            for (uint32_t x = 0; x < m->width; x += 4) {
                const uint8_t *g = row + (x / 4) * 5;
                uint8_t lsb = g[4];
                for (uint32_t k = 0; k < 4; k++) {
                    uint32_t v10 = ((uint32_t)g[k] << 2) | ((lsb >> (2 * k)) & 3u);
                    if (v10 < minp) minp = v10;
                    if (v10 > maxp) maxp = v10;
                }
            }
        }
        snprintf(cam_status, sizeof(cam_status),
            "mode=%d %s pkt=0x%x mux=%ux%u wcnt=%u err=0x%x changed=%u/%u pix=[%u..%u] total=%llu",
            mode, (sensor == TBCAM_SENSOR_REAR) ? "OV13B10" : "SC820CS",
            pkt, mux_sz & 0xffffu, mux_sz >> 16, wcnt, sv_err,
            changed, m->frame_bytes, minp, maxp, (unsigned long long)cam_total_frames);
        printf("tb375fc-cam: %s\n", cam_status);
    } else {
        tbcam_stream_stop_locked();
    }
    lck_mtx_unlock(cam_lock);
    return err;
}

static int
tbcam_probe_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    int val = (int)cam_probes;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (!err && req->newptr && val >= 1 && val <= 9) err = tbcam_run_probe(val);
    return err;
}
static int
tbcam_frame_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!cam_buf_va[0]) return ENOENT;
    return SYSCTL_OUT(req, (const void *)cam_buf_va[0], cam_last_frame_bytes);
}
static int
tbcam_eeprom_rear_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!cam_eeprom_rear_ok) return ENOENT;
    return SYSCTL_OUT(req, cam_eeprom_rear, sizeof(cam_eeprom_rear));
}
static int
tbcam_eeprom_front_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!cam_eeprom_front_ok) return ENOENT;
    return SYSCTL_OUT(req, cam_eeprom_front, sizeof(cam_eeprom_front));
}
SYSCTL_PROC(_kern, OID_AUTO, tbcam_probe, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, tbcam_probe_sysctl, "I", "Run TB375FC camera probe (1=IDs+EEPROM, 2/3=F2MP, 4/5=R3MP, 6/7=F8MP, 8/9=R13MP)");
SYSCTL_PROC(_kern, OID_AUTO, tbcam_frame, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbcam_frame_sysctl, "-", "Last captured MIPI RAW10 frame");
SYSCTL_PROC(_kern, OID_AUTO, tbcam_eeprom_rear, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbcam_eeprom_rear_sysctl, "-", "Rear OV13B10 factory EEPROM (2048 B)");
SYSCTL_PROC(_kern, OID_AUTO, tbcam_eeprom_front, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbcam_eeprom_front_sysctl, "-", "Front SC820CS factory EEPROM (2048 B)");
SYSCTL_STRING(_kern, OID_AUTO, tbcam_status, CTLFLAG_RD, cam_status, sizeof(cam_status),
    "TB375FC camera status");

static void
tbcam_start(void)
{
    cam_lck_grp = lck_grp_alloc_init("tb375fc-cam", LCK_GRP_ATTR_NULL);
    cam_lock = lck_mtx_alloc_init(cam_lck_grp, LCK_ATTR_NULL);
    int major = cdevsw_add(-1, &tbcam_cdevsw);
    if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, 0, 0, 0666, "hakios-camera") == NULL) {
        printf("tb375fc-cam: failed to create /dev/hakios-camera\n");
        return;
    }
    printf("tb375fc-cam: /dev/hakios-camera registered (dual OV13B10 2104/4208 + SC820CS 1632/3264 + EEPROM)\n");
}

static void
tbcam_stop_for_return(void)
{
    if (!cam_lock) return;
    lck_mtx_lock(cam_lock);
    tbcam_stream_stop_locked();
    if (cam_iommu_ready && cam_pt_va && cam_miommu) {
        uint32_t *l1 = (uint32_t *)cam_pt_va;
        for (unsigned i = 0; i < 40; i++) l1[64 + i] = 0;
        cam_cache_civac(cam_pt_va, 65536);
        if (cam_hyp_en == 1) (void)cam_smc4(0xbb00ffa7ULL, 0x04000000ULL, 0x067ff000ULL, 0);
        cam_wr32(cam_miommu, 0x048, cam_sv_mmu_048);
        cam_wr32(cam_miommu, 0x110, cam_sv_mmu_110);
        cam_wr32(cam_miommu, 0x02c, 3u);
        cam_wr32(cam_miommu, 0x020, 2u);
    }
    for (unsigned b = 0; b < 2; b++) {
        if (cam_buf_va[b] && cam_buf_cap) {
            kmem_free(kernel_map, cam_buf_va[b], cam_buf_cap);
            cam_buf_va[b] = 0; cam_buf_pa[b] = 0; cam_buf_iova[b] = 0;
        }
    }
    cam_buf_cap = 0;
    lck_mtx_unlock(cam_lock);
}

#endif /* TB375FC_CAM_H */
