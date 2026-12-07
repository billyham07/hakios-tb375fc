/* TB375FC built-in microphone: MT6368 AIN0 -> PGA_L -> ADC_L -> MTKAIF -> MT6897 AFE ADDA_UL0 -> VUL0
 * (48 kHz S16_LE mono, on-demand via /dev/hakios-mic).
 *
 * References:
 *   - work/references/ipocos/ios16/kernel-hardware.patch (bsd/dev/hakios.mtk_audio.c + hakios.mtk_mic_ring.h)
 *   - work/references/buntos-TB375FC/kernel/tb375fc/patches/0162-ASoC-codecs-add-the-MediaTek-MT6368-capture-path.patch
 *   - work/references/buntos-TB375FC/kernel/tb375fc/patches/0163-ASoC-mediatek-add-the-MT6897-AFE-and-its-machine-driver.patch
 *   - work/references/buntos-TB375FC/kernel/tb375fc/dts/mediatek/mt6897-lenovo-tb375fc.dts (SID 5 MT6368, SID 9 MT6685,
 *     mic-type-0 = 3 DCC, GPIO 222/223/229/230 func 1) and HiFi.conf (AIN0 -> PGA_L -> ADC_L -> UL1_CH1 -> VUL0).
 *
 * Included from hakios.tb375fc_wdt.c after tb375fc_wifi.h and tb375fc_lpm.h.
 * Uses AFE SRAM at 0x11060000 (16 KiB, 1 page of io_submap; speaker DL0 uses DRAM so there is no overlap).
 */
#include <sys/conf.h>
#include <sys/uio.h>
#include <miscfs/devfs/devfs.h>

#define TBM_SID          5u          /* MT6368 PMIC */
#define TBM_CLK_SID      9u          /* MT6685 DCXO */
#define TBM_CLK_REG      0x079eu     /* MT6685_DCXO_EXTBUF5_CW0 */
#define TBM_CLK_MASK     0x07u       /* XO_BBCK5_MODE[1:0] + XO_BBCK5_EN_M[2] */
#define TBM_DMA_BASE     0x11060000u /* 16 KiB aligned inside MT6897 AFE SRAM (0x11059000..) */
#define TBM_DMA_BYTES    0x4000u     /* 16 KiB = 8192 mono S16LE frames (~170 ms at 48 kHz) */
#define TBM_DMA_GUARD    32u         /* leave one VUL0 burst unread behind CUR */

#define TBM_VUL0_BASE_MSB 0x4d60u
#define TBM_VUL0_BASE     0x4d64u
#define TBM_VUL0_CUR_MSB  0x4d68u
#define TBM_VUL0_CUR      0x4d6cu
#define TBM_VUL0_END_MSB  0x4d70u
#define TBM_VUL0_END      0x4d74u
#define TBM_VUL0_CON0     0x4d80u
#define TBM_VUL0_ON       (1u << 28)
#define TBM_VUL0_PCM      ((10u << 8) | (1u << 4) | (1u << 3)) /* 48 kHz, mono, 16-bit */

#define TBM_GPIO_CLK_REG  0x4b0u     /* GPIO 222 AUD_CLK_MOSI, 223 AUD_SYNC_MOSI */
#define TBM_GPIO_CLK_MASK 0xff000000u
#define TBM_GPIO_DAT_REG  0x4c0u     /* GPIO 229 AUD_DAT_MISO0, 230 AUD_DAT_MISO1 */
#define TBM_GPIO_DAT_MASK 0x0ff00000u

static LCK_GRP_DECLARE(tbm_lck_grp, "tb375fc-mic");
static LCK_MTX_DECLARE(tbm_lock, &tbm_lck_grp);

static vm_offset_t tbm_afe, tbm_sram, tbm_gpio;
static int tbm_registered, tbm_stopping;
static uint32_t tbm_gain = 3;        /* 0..4 -> 0/6/12/18/24 dB (buntOS uses 4, iPocOS uses 2) */
static uint32_t tbm_tail;
static uint64_t tbm_last_read;
static uint64_t tbm_frames, tbm_nonzero;
static uint32_t tbm_opens, tbm_peak, tbm_last_rc, tbm_last_mtkaif, tbm_last_adda;
static int tbm_last_err;
static char tbm_probe_summary[160] = "none";

static inline uint32_t tbm_rd(vm_offset_t b, uint32_t o) { return *(volatile uint32_t *)(b + o); }
static inline void tbm_wr(vm_offset_t b, uint32_t o, uint32_t v)
{
    *(volatile uint32_t *)(b + o) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}
static inline void tbm_rmw(vm_offset_t b, uint32_t o, uint32_t mask, uint32_t val)
{
    tbm_wr(b, o, (tbm_rd(b, o) & ~mask) | (val & mask));
}

/* Acquire PMIF SWINF2 cleanly without racing keys/wifi/gpu/lpm. */
static int
tbm_spmi_acquire(void)
{
    if (!k_pmif) return -1;
    uint64_t end = b_uptime_ms() + 2000;
    while (!__sync_bool_compare_and_swap(&k_hold, 0, 1)) {
        if (b_uptime_ms() >= end) return -1;
        IOSleep(10);
    }
    IOSleep(25); /* let tb375fc_keys' 20 ms loop finish any in-flight read */
    return 0;
}

static void
tbm_spmi_release(void)
{
    __sync_lock_release(&k_hold);
}

static int
tbm_spmi_rd(uint32_t sid, uint16_t reg)
{
    uint8_t v = 0;
    return w_spmi_rd(sid, reg, &v) == 0 ? (int)v : -1;
}

static bool
tbm_spmi_wr_verify(uint32_t sid, uint16_t reg, uint8_t val)
{
    if (w_spmi_wr_raw(sid, reg, val) != 0) return false;
    uint8_t rb = 0;
    if (w_spmi_rd(sid, reg, &rb) != 0 || rb != val) {
        printf("tb375fc-mic: spmi sid%u reg=0x%04x wr=0x%02x rb=0x%02x\n", sid, reg, val, rb);
        return false;
    }
    return true;
}

struct tbm_codec_step {
    uint16_t reg;
    uint8_t mask, value;
    uint16_t wait_us;
};

/* MT6368 AIFTX, DCC clock, MIC_BIAS_0, left PGA (AIN0) and ADC_L DAPM order. */
static const struct tbm_codec_step tbm_codec_steps[] = {
    {0x1db9, 0x0f, 0x0c, 0},    /* VAUD18 selector: 1.8 V */
    {0x1cb2, 0x01, 0x01, 680},  /* VAUD18 enable */
    {0x25a2, 0x10, 0x00, 0},    /* AUDGLB power on */
    {0x2537, 0x03, 0x01, 0},    /* CLKSQ Audio selects internal DCXO */
    {0x230c, 0x06, 0x00, 250},  /* AUDIF_CK and AUD_CK ungate */
    {0x238f, 0xb5, 0x00, 250},  /* AUDIO_TOP_CON0: AFE, ADC, PWR_CLK, DL_PREDIST ungate */
    {0x2388, 0x01, 0x01, 0},    /* AFE_ON */
    {0x00d3, 0x3f, 0x09, 0},    /* PMIC GPIO_MODE8: MISO clock and data pins */
    {0x00d6, 0x07, 0x01, 0},    /* PMIC GPIO_MODE9 */
    {0x23bc, 0xff, 0x10, 0},    /* MTKAIF protocol 2, clock phase 2 */
    {0x23bd, 0xff, 0x02, 0},
    {0x23d3, 0xff, 0x12, 0},    /* AFE_AUD_PAD_TOP */
    {0x23d3, 0xff, 0x13, 0},
    {0x23de, 0x0f, 0x00, 0},    /* MISO0 and MISO1 select UL1_CH1 */
    {0x23ce, 0xff, 0x03, 0},    /* DCC clock */
    {0x23cd, 0xf7, 0x22, 0},
    {0x23cd, 0xf7, 0x20, 0},
    {0x23cd, 0xf7, 0x21, 0},
    {0x23cf, 0xff, 0x10, 0},
    {0x2528, 0xff, 0x00, 0},    /* DCC mic, no ECM switches */
    {0x2527, 0x75, 0x21, 0},    /* MICBIAS0 at 1.9 V, normal power */
    {0x2508, 0xc7, 0x45, 0},    /* AIN0, PGA_L on, DCC precharge */
    {0x2509, 0x07, 0x03, 0},    /* PGA_L gain (overridden at runtime by tbm_gain) */
    {0x2508, 0x02, 0x02, 0},    /* DCC on */
    {0x2512, 0x7f, 0x21, 0},    /* ADC clock, divide by 4 */
    {0x2509, 0x70, 0x50, 1000}, /* ADC_L selects PGA_L and powers on */
    {0x2508, 0x04, 0x00, 0},    /* DCC precharge off */
    {0x238a, 0xff, 0x00, 0},    /* analog uplink */
    {0x238b, 0x03, 0x01, 0},    /* UL_SDM_3_LEVEL=0 (analog), UL_SRC_ON=1 */
};

struct tbm_afe_step {
    uint16_t reg;
    uint32_t mask, value;
};

static const struct tbm_afe_step tbm_afe_steps[] = {
    {0x0000, 0xffffffffu, 0x00000000u}, /* AUDIO_TOP_CON0..4 ungate (safe if speaker already 0) */
    {0x0004, 0xffffffffu, 0x00000000u},
    {0x0008, 0xffffffffu, 0x00000000u},
    {0x000c, 0xffffffffu, 0x00000000u},
    {0x0010, 0xffffffffu, 0x00000000u},
    {0x4380, 1u << 0, 1u << 0},         /* AFE_CBIP_CFG0 */
    {0x0014, 0x3u, 0x3u},               /* AUDIO_ENGEN_CON0: 26M + ADDA 3.25 MHz */
    {0x1190, 0x80010000u, 0x80010000u}, /* AFE_MTKAIF0_CFG0: protocol 2 + clkinv */
    {0x11f0, 0x80010000u, 0x80010000u}, /* AFE_MTKAIF1_CFG0: protocol 2 + clkinv */
    {0x1198, 1u, 0u},                   /* AFE_MTKAIF0_RX_CFG0: analog input */
    {0x1204, 0xffu, 0xb9u},             /* AFE_AUD_PAD_TOP_CFG0: P2 CLK P2 + RX FIFO on */
    {0x0bec, 0xffffffffu, 0x00000000u}, /* ADDA UL0 35 Hz HPF IIR coeffs for 48 kHz */
    {0x0bf0, 0xffffffffu, 0x00003fb8u},
    {0x0bf4, 0xffffffffu, 0x3fb80000u},
    {0x0bf8, 0xffffffffu, 0x3fb80000u},
    {0x0bfc, 0xffffffffu, 0x0000c048u},
    {0x0bd0, 0xffffffffu, (3u << 17) | (1u << 10) | 1u}, /* ADDA UL0 48k + IIR + ON */
    {0x22c0, 1u << 16, 1u << 16},       /* AFE_CONN018_0: ADDA_UL_CH1 -> VUL0_CH1 */
    {TBM_VUL0_BASE_MSB, 7u, 0u},
    {TBM_VUL0_BASE, 0xffffffffu, TBM_DMA_BASE},
    {TBM_VUL0_END_MSB, 7u, 0u},
    {TBM_VUL0_END, 0xffffffffu, TBM_DMA_BASE + TBM_DMA_BYTES - 1u},
    {TBM_VUL0_CON0, TBM_VUL0_ON | (31u << 8) | 0x3fu, TBM_VUL0_ON | TBM_VUL0_PCM},
};

#define TBM_N_CODEC (sizeof(tbm_codec_steps) / sizeof(tbm_codec_steps[0]))
#define TBM_N_AFE   (sizeof(tbm_afe_steps) / sizeof(tbm_afe_steps[0]))

static uint32_t tbm_pin_clk_saved, tbm_pin_dat_saved;
static uint32_t tbm_afe_saved[TBM_N_AFE];
static uint8_t tbm_codec_saved[TBM_N_CODEC];
static unsigned tbm_codec_applied;
static int tbm_clk_saved = -1;
static int tbm_lpm_woke_pd;

static inline bool
tbm_offset(uint32_t pointer, uint32_t *offset)
{
    uint32_t rel = pointer - TBM_DMA_BASE;
    if (rel >= TBM_DMA_BYTES) return false;
    *offset = rel & ~1u;
    return true;
}

static inline uint32_t
tbm_ready(uint32_t head, uint32_t tail)
{
    uint32_t dist = head >= tail ? head - tail : TBM_DMA_BYTES - tail + head;
    return dist > TBM_DMA_GUARD ? dist - TBM_DMA_GUARD : 0;
}

static bool
tbm_cursor(uint32_t *offset)
{
    return (tbm_rd(tbm_afe, TBM_VUL0_CUR_MSB) & 7u) == 0 &&
           tbm_offset(tbm_rd(tbm_afe, TBM_VUL0_CUR), offset);
}

/* Caller holds tbm_spmi_acquire(). */
static void
tbm_restore_clock_locked(void)
{
    if (tbm_clk_saved < 0) return;
    int cur = tbm_spmi_rd(TBM_CLK_SID, TBM_CLK_REG);
    if (cur < 0 || !tbm_spmi_wr_verify(TBM_CLK_SID, TBM_CLK_REG,
            (uint8_t)((cur & ~TBM_CLK_MASK) | tbm_clk_saved))) {
        printf("tb375fc-mic: XO_BBCK5 restore failed\n");
    }
    tbm_clk_saved = -1;
}

/* Caller holds tbm_spmi_acquire(). */
static void
tbm_restore_codec_locked(void)
{
    bool ok = true;
    while (tbm_codec_applied != 0) {
        unsigned i = --tbm_codec_applied;
        const struct tbm_codec_step *s = &tbm_codec_steps[i];
        int cur = tbm_spmi_rd(TBM_SID, s->reg);
        if (cur < 0) { ok = false; continue; }
        uint8_t want = (uint8_t)((cur & ~s->mask) | (tbm_codec_saved[i] & s->mask));
        if (want != (uint8_t)cur)
            ok = tbm_spmi_wr_verify(TBM_SID, s->reg, want) && ok;
    }
    if (!ok) printf("tb375fc-mic: codec restore had errors\n");
    tbm_restore_clock_locked();
}

/* Caller holds tbm_lock. */
static void
tbm_stop_locked(void)
{
    if (!mic_active) return;
    /* Stop VUL0 -> ADDA -> MTKAIF -> clocks in reverse order; preserve speaker bits via mask. */
    for (unsigned i = TBM_N_AFE; i != 0;) {
        --i;
        /* If speaker is actively running, keep AUDIO_TOP_CON0..4 and CBIP open. */
        if (a_worker && i <= 5) continue;
        if (a_worker && tbm_afe_steps[i].reg == 0x0014u) {
            /* Keep AFE_ON (bit 0) for active speaker DL0; only restore ADDA bit 1. */
            tbm_rmw(tbm_afe, 0x0014u, 0x2u, tbm_afe_saved[i]);
            continue;
        }
        tbm_rmw(tbm_afe, tbm_afe_steps[i].reg, tbm_afe_steps[i].mask, tbm_afe_saved[i]);
    }
    delay(150);
    tbm_rmw(tbm_gpio, TBM_GPIO_DAT_REG, TBM_GPIO_DAT_MASK, tbm_pin_dat_saved);
    tbm_rmw(tbm_gpio, TBM_GPIO_CLK_REG, TBM_GPIO_CLK_MASK, tbm_pin_clk_saved);
    if (tbm_spmi_acquire() == 0) {
        tbm_restore_codec_locked();
        tbm_spmi_release();
    } else {
        printf("tb375fc-mic: spmi acquire failed during stop\n");
    }
    mic_active = 0;
    tbm_lpm_woke_pd = 0;
}

/* Caller holds tbm_lock. */
static int
tbm_start_locked(void)
{
    if (tbm_stopping || tb_stopping) return ENODEV;
    if (mic_active) return EBUSY;

    /* Ensure audio SPM power domain and PERAO2 audio clocks are on (LPM may have gated them). */
    lpm_map_all();
    if (!lpm_spm || !lpm_perao) { tbm_last_err = ENODEV; return ENODEV; }
    if (lpm_pd_off_mask & (1u << 2)) {
        if (lpm_pd_on(2) != 0) {
            printf("tb375fc-mic: failed to power on audio domain\n");
            tbm_last_err = EIO;
            return EIO;
        }
        tbm_lpm_woke_pd = 1;
    }
    lpm_w32(lpm_perao, 0x38, 0x00000007u); /* ungate PERAO2 AUDIO_SLV/MST/INTBUS */
    uint32_t pwr = p_r32(lpm_spm, 0xe2c);
    if ((pwr & 0xc0000000u) != 0xc0000000u) {
        printf("tb375fc-mic: audio domain off (PWR_CON=0x%08x)\n", pwr);
        tbm_last_err = EIO;
        return EIO;
    }
    if (tbm_rd(tbm_afe, TBM_VUL0_CON0) & TBM_VUL0_ON) {
        printf("tb375fc-mic: VUL0 already active (CON0=0x%08x)\n", tbm_rd(tbm_afe, TBM_VUL0_CON0));
        tbm_last_err = EBUSY;
        return EBUSY;
    }

    if (tbm_spmi_acquire() != 0) {
        printf("tb375fc-mic: spmi acquire timeout\n");
        tbm_last_err = ETIMEDOUT;
        return ETIMEDOUT;
    }

    int rail = tbm_spmi_rd(TBM_SID, 0x1cb2);
    int volt = tbm_spmi_rd(TBM_SID, 0x1db9);
    if (rail < 0 || volt < 0) {
        tbm_spmi_release();
        tbm_last_err = EIO;
        return EIO;
    }
    if ((rail & 1) && (volt & 0x0f) != 0x0c) {
        printf("tb375fc-mic: VAUD18 already on at sel=0x%x\n", volt & 0x0f);
        tbm_spmi_release();
        tbm_last_err = EBUSY;
        return EBUSY;
    }

    /* MT6685 XO_BBCK5 26 MHz audio clock buffer */
    int clk = tbm_spmi_rd(TBM_CLK_SID, TBM_CLK_REG);
    if (clk < 0) {
        tbm_spmi_release();
        tbm_last_err = EIO;
        return EIO;
    }
    tbm_clk_saved = clk & TBM_CLK_MASK;
    uint8_t clk_on = (uint8_t)((clk & ~TBM_CLK_MASK) | 4u);
    if (!tbm_spmi_wr_verify(TBM_CLK_SID, TBM_CLK_REG, clk_on)) {
        printf("tb375fc-mic: XO_BBCK5 enable failed\n");
        tbm_restore_clock_locked();
        tbm_spmi_release();
        tbm_last_err = EIO;
        return EIO;
    }
    delay(420);

    tbm_codec_applied = 0;
    for (unsigned i = 0; i < TBM_N_CODEC; i++) {
        const struct tbm_codec_step *s = &tbm_codec_steps[i];
        int old = tbm_spmi_rd(TBM_SID, s->reg);
        if (old < 0) {
            printf("tb375fc-mic: codec rd fail at 0x%04x\n", s->reg);
            tbm_restore_codec_locked();
            tbm_spmi_release();
            tbm_last_err = EIO;
            return EIO;
        }
        uint8_t val_bits = s->value;
        if (s->reg == 0x2509 && s->mask == 0x07)
            val_bits = (uint8_t)(tbm_gain > 4 ? 4 : tbm_gain);
        uint8_t val = (uint8_t)((old & ~s->mask) | (val_bits & s->mask));
        tbm_codec_saved[tbm_codec_applied++] = (uint8_t)old;
        if (val != (uint8_t)old && !tbm_spmi_wr_verify(TBM_SID, s->reg, val)) {
            printf("tb375fc-mic: codec wr fail at 0x%04x\n", s->reg);
            tbm_restore_codec_locked();
            tbm_spmi_release();
            tbm_last_err = EIO;
            return EIO;
        }
        if (s->wait_us) delay(s->wait_us);
        /* mt_adc_l_event (buntOS 0162): guard against stuck ADC_L RC calibration 0x00 / 0x1f */
        if (s->reg == 0x2509 && s->mask == 0x70) {
            int rc = tbm_spmi_rd(TBM_SID, 0x251d);
            if (rc >= 0 && ((rc & 0x1f) == 0x00 || (rc & 0x1f) == 0x1f)) {
                (void)tbm_spmi_wr_verify(TBM_SID, 0x2509, (uint8_t)(val & ~0x10u));
                delay(50);
                (void)tbm_spmi_wr_verify(TBM_SID, 0x2509, val);
                delay(640);
            }
        }
    }

    int rc = tbm_spmi_rd(TBM_SID, 0x251d);
    int mtkaif = tbm_spmi_rd(TBM_SID, 0x23b1);
    tbm_spmi_release();

    /* Configure SoC MTKAIF pins and AFE ADDA_UL0 -> VUL0 SRAM ring */
    for (uint32_t o = 0; o < TBM_DMA_BYTES; o += 4) tbm_wr(tbm_sram, o, 0);

    tbm_pin_clk_saved = tbm_rd(tbm_gpio, TBM_GPIO_CLK_REG);
    tbm_pin_dat_saved = tbm_rd(tbm_gpio, TBM_GPIO_DAT_REG);
    tbm_rmw(tbm_gpio, TBM_GPIO_CLK_REG, TBM_GPIO_CLK_MASK, 0x11000000u);
    tbm_rmw(tbm_gpio, TBM_GPIO_DAT_REG, TBM_GPIO_DAT_MASK, 0x01100000u);

    for (unsigned i = 0; i < TBM_N_AFE; i++) {
        tbm_afe_saved[i] = tbm_rd(tbm_afe, tbm_afe_steps[i].reg);
        tbm_rmw(tbm_afe, tbm_afe_steps[i].reg, tbm_afe_steps[i].mask, tbm_afe_steps[i].value);
    }

    uint32_t before = 0, after = 0;
    delay(1000);
    bool valid = tbm_cursor(&before);
    delay(2000);
    if (!valid || !tbm_cursor(&after) || before == after) {
        printf("tb375fc-mic: VUL0 did not advance (CUR=0x%08x MSB=0x%08x CON0=0x%08x ENGEN=0x%08x)\n",
            tbm_rd(tbm_afe, TBM_VUL0_CUR), tbm_rd(tbm_afe, TBM_VUL0_CUR_MSB),
            tbm_rd(tbm_afe, TBM_VUL0_CON0), tbm_rd(tbm_afe, 0x14));
        mic_active = 1; /* allow tbm_stop_locked to undo */
        tbm_stop_locked();
        tbm_last_err = EIO;
        return EIO;
    }

    /* Wait ~80 ms (~17 tau of the 35 Hz ADDA UL0 HPF) so the DCC/ADC startup DC transient
     * (-18000 -> 0) fully decays before exposing samples to userspace / CoreAudio. */
    IOSleep(80);
    (void)tbm_cursor(&after);
    tbm_tail = after;
    tbm_last_read = b_uptime_ms();
    tbm_frames = tbm_nonzero = 0;
    tbm_peak = 0;
    tbm_opens++;
    tbm_last_rc = rc >= 0 ? (uint32_t)rc : 0xff;
    tbm_last_mtkaif = mtkaif >= 0 ? (uint32_t)mtkaif : 0xff;
    tbm_last_adda = tbm_rd(tbm_afe, 0x0be4);
    tbm_last_err = 0;
    mic_active = 1;
    printf("tb375fc-mic: started VUL0 48kHz S16_LE mono gain=%u(%udB) CUR=0x%08x->0x%08x RC=0x%02x MTKAIF=0x%02x ADDA=0x%08x\n",
        tbm_gain, tbm_gain * 6, TBM_DMA_BASE + before, TBM_DMA_BASE + after,
        tbm_last_rc, tbm_last_mtkaif, tbm_last_adda);
    return 0;
}

static int
tbm_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *proc)
{
    lck_mtx_lock(&tbm_lock);
    int err = tbm_start_locked();
    lck_mtx_unlock(&tbm_lock);
    return err;
}

static int
tbm_close(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *proc)
{
    lck_mtx_lock(&tbm_lock);
    if (mic_active) {
        tbm_stop_locked();
        printf("tb375fc-mic: closed frames=%llu nonzero=%llu peak=%u\n",
            tbm_frames, tbm_nonzero, tbm_peak);
    }
    lck_mtx_unlock(&tbm_lock);
    return 0;
}

static int
tbm_read(__unused dev_t dev, struct uio *uio, __unused int flags)
{
    int16_t samples[1024];
    uint32_t head = 0;
    lck_mtx_lock(&tbm_lock);
    if (!mic_active || !tbm_cursor(&head)) {
        lck_mtx_unlock(&tbm_lock);
        return EIO;
    }
    uint64_t now_ms = b_uptime_ms();
    uint64_t age_ms = now_ms >= tbm_last_read ? now_ms - tbm_last_read : 0;
    tbm_last_read = now_ms;
    if (age_ms > 120) {
        tbm_tail = (head + TBM_DMA_BYTES - 1920u) % TBM_DMA_BYTES;
    }
    uint32_t bytes = tbm_ready(head, tbm_tail);
    if (bytes > sizeof(samples)) bytes = sizeof(samples);
    uint64_t resid = (uint64_t)uio_resid(uio) & ~1ull;
    if (bytes > resid) bytes = (uint32_t)resid;
    uint32_t n = bytes / 2;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t off = (tbm_tail + i * 2) % TBM_DMA_BYTES;
        uint32_t word = tbm_rd(tbm_sram, off & ~3u);
        samples[i] = (int16_t)(word >> ((off & 2) * 8));
    }
    int err = bytes ? uiomove((caddr_t)samples, (int)bytes, uio) : 0;
    if (!err && n) {
        tbm_tail = (tbm_tail + bytes) % TBM_DMA_BYTES;
        tbm_frames += n;
        for (uint32_t i = 0; i < n; i++) {
            int v = samples[i];
            uint32_t mag = v < 0 ? (uint32_t)-v : (uint32_t)v;
            if (mag) tbm_nonzero++;
            if (mag > tbm_peak) tbm_peak = mag;
        }
    }
    lck_mtx_unlock(&tbm_lock);
    return err;
}

static const struct cdevsw tbm_cdevsw = {
    .d_open = tbm_open, .d_close = tbm_close, .d_read = tbm_read, .d_write = eno_rdwrt,
    .d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
    .d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0,
};

static int
tbm_sysctl_status(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    char buf[320];
    uint32_t cur = tbm_afe && mic_active ? tbm_rd(tbm_afe, TBM_VUL0_CUR) : 0;
    uint32_t con0 = tbm_afe && mic_active ? tbm_rd(tbm_afe, TBM_VUL0_CON0) : 0;
    snprintf(buf, sizeof(buf),
        "reg=%d active=%d opens=%u gain=%u(%udB) frames=%llu nonzero=%llu peak=%u rc=0x%02x mtkaif=0x%02x adda=0x%08x cur=0x%08x con0=0x%08x err=%d probe=[%s]",
        tbm_registered, mic_active, tbm_opens, tbm_gain, tbm_gain * 6,
        tbm_frames, tbm_nonzero, tbm_peak, tbm_last_rc, tbm_last_mtkaif, tbm_last_adda,
        cur, con0, tbm_last_err, tbm_probe_summary);
    return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}
SYSCTL_PROC(_kern, OID_AUTO, tbmic_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbm_sysctl_status, "A", "TB375FC microphone status");

static int
tbm_sysctl_gain(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    int val = (int)tbm_gain;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (!err && req->newptr) {
        if (val < 0) val = 0;
        if (val > 4) val = 4;
        lck_mtx_lock(&tbm_lock);
        tbm_gain = (uint32_t)val;
        if (mic_active && tbm_spmi_acquire() == 0) {
            int cur = tbm_spmi_rd(TBM_SID, 0x2509);
            if (cur >= 0)
                (void)tbm_spmi_wr_verify(TBM_SID, 0x2509, (uint8_t)((cur & ~0x07u) | tbm_gain));
            tbm_spmi_release();
        }
        lck_mtx_unlock(&tbm_lock);
        printf("tb375fc-mic: gain set to %u (%u dB)\n", tbm_gain, tbm_gain * 6);
    }
    return err;
}
SYSCTL_PROC(_kern, OID_AUTO, tbmic_gain, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, tbm_sysctl_gain, "I", "TB375FC microphone PGA1 gain step 0..4 (0..24 dB)");

/* Write 1 (or ms duration 100..2000) to run a self-contained hardware capture test. */
static int
tbm_sysctl_probe(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    int val = 0;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr || val <= 0) return err;
    unsigned ms = (val >= 100 && val <= 2000) ? (unsigned)val : 500;

    lck_mtx_lock(&tbm_lock);
    if (!tbm_registered) { lck_mtx_unlock(&tbm_lock); return ENODEV; }
    if (mic_active) { lck_mtx_unlock(&tbm_lock); return EBUSY; }
    err = tbm_start_locked();
    if (err) {
        snprintf(tbm_probe_summary, sizeof(tbm_probe_summary), "start_err=%d", err);
        lck_mtx_unlock(&tbm_lock);
        return err;
    }

    uint64_t t_end = b_uptime_ms() + ms;
    uint64_t total = 0, nz = 0, sum_abs = 0, sum_sq = 0;
    int64_t sum = 0;
    int smin = 32767, smax = -32768;
    uint32_t peak = 0;
    int16_t first8[8] = {0};

    while (b_uptime_ms() < t_end && !tb_stopping) {
        uint32_t head = 0;
        if (tbm_cursor(&head)) {
            uint32_t bytes = tbm_ready(head, tbm_tail);
            uint32_t n = bytes / 2;
            for (uint32_t i = 0; i < n; i++) {
                uint32_t off = (tbm_tail + i * 2) % TBM_DMA_BYTES;
                uint32_t word = tbm_rd(tbm_sram, off & ~3u);
                int16_t s = (int16_t)(word >> ((off & 2) * 8));
                if (total < 8) first8[total] = s;
                total++;
                sum += s;
                int v = s;
                uint32_t mag = v < 0 ? (uint32_t)-v : (uint32_t)v;
                if (mag) nz++;
                if (mag > peak) peak = mag;
                sum_abs += mag;
                sum_sq += (uint64_t)mag * mag;
                if (v < smin) smin = v;
                if (v > smax) smax = v;
            }
            tbm_tail = (tbm_tail + n * 2) % TBM_DMA_BYTES;
        }
        IOSleep(10);
    }

    tbm_stop_locked();
    lck_mtx_unlock(&tbm_lock);

    int64_t mean = total ? (sum / (int64_t)total) : 0;
    uint64_t avg_abs = total ? (sum_abs / total) : 0;
    uint64_t mean_sq = total ? (sum_sq / total) : 0;
    /* integer sqrt for RMS */
    uint64_t rms = 0, bit = 1ULL << 30;
    while (bit > mean_sq) bit >>= 2;
    while (bit) {
        if (mean_sq >= rms + bit) { mean_sq -= rms + bit; rms = (rms >> 1) + bit; }
        else rms >>= 1;
        bit >>= 2;
    }
    snprintf(tbm_probe_summary, sizeof(tbm_probe_summary),
        "ms=%u frames=%llu nz=%llu min=%d max=%d mean=%lld avg=%llu rms=%llu peak=%u",
        ms, total, nz, total ? smin : 0, total ? smax : 0, mean, avg_abs, rms, peak);
    printf("tb375fc-mic: probe %s first=[%d,%d,%d,%d,%d,%d,%d,%d]\n",
        tbm_probe_summary,
        first8[0], first8[1], first8[2], first8[3], first8[4], first8[5], first8[6], first8[7]);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbmic_probe, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, tbm_sysctl_probe, "I", "TB375FC microphone hardware capture probe");

static void
tbmic_stop_for_return(void)
{
    lck_mtx_lock(&tbm_lock);
    tbm_stopping = 1;
    if (mic_active) {
        tbm_stop_locked();
        printf("tb375fc-mic: stopped for orderly return\n");
    }
    lck_mtx_unlock(&tbm_lock);
}

static void
tbmic_init_thread(__unused void *arg, __unused wait_result_t wr)
{
    /* Wait briefly for devfs and tbkeys (k_pmif) to settle, before Wi-Fi starts at 15s. */
    IOSleep(2000);
    if (tb_stopping) return;

    if (tbm_spmi_acquire() != 0) {
        printf("tb375fc-mic: spmi acquire failed during probe\n");
        return;
    }
    int id = tbm_spmi_rd(TBM_SID, 0x0b); /* MT6368 PMIC_SWCID */
    int smt2 = tbm_spmi_rd(TBM_SID, 0x23);
    int smt3 = tbm_spmi_rd(TBM_SID, 0x24);
    int dcxo = tbm_spmi_rd(TBM_CLK_SID, TBM_CLK_REG);
    tbm_spmi_release();

    if (id != 0x68) {
        printf("tb375fc-mic: unexpected PMIC_SWCID=0x%x (want 0x68)\n", id);
        return;
    }

    tbm_afe = ml_io_map(0x11050000ULL, 0x9000);
    tbm_sram = ml_io_map(TBM_DMA_BASE, TBM_DMA_BYTES);
    tbm_gpio = a_gpio ? a_gpio : ml_io_map(0x10005000ULL, 0x1000);
    if (!tbm_afe || !tbm_sram || !tbm_gpio) {
        printf("tb375fc-mic: ml_io_map failed (afe=%p sram=%p gpio=%p)\n",
            (void *)tbm_afe, (void *)tbm_sram, (void *)tbm_gpio);
        return;
    }

    int major = cdevsw_add(-1, &tbm_cdevsw);
    if (major < 0 || !devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-mic")) {
        printf("tb375fc-mic: /dev/hakios-mic creation failed (major=%d)\n", major);
        if (major >= 0) (void)cdevsw_remove(major, &tbm_cdevsw);
        return;
    }

    tbm_registered = 1;
    printf("tb375fc-mic: /dev/hakios-mic ready (MT6368 id=0x%02x smt=0x%02x/0x%02x dcxo=0x%02x gain=%u)\n",
        id, smt2, smt3, dcxo, tbm_gain);
}

static void
tbmic_start(void)
{
    uint32_t on = 1;
    PE_parse_boot_argn("tbmic", &on, sizeof(on));
    PE_parse_boot_argn("tbmic_gain", &tbm_gain, sizeof(tbm_gain));
    if (tbm_gain > 4) tbm_gain = 4;
    if (!on) return;
    thread_t th;
    if (kernel_thread_start(tbmic_init_thread, NULL, &th) == KERN_SUCCESS)
        thread_deallocate(th);
}
