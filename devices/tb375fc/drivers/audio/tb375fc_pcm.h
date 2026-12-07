/* HakiOS' existing /dev/hakios-audio / HakiosAudio.driver ABI, with an MT6897 sink.
 * Sink/volume contract: hakios.audio.c and upstream redwood_audio.c.
 * The HAL writer never waits for hardware; this worker feeds a cyclic DL0 DMA ring.
 */
#include <kern/locks.h>
#include <sys/hakios.audio.h>

#define AF_FIFO_FRAMES 16384u
static LCK_GRP_DECLARE(af_lck_grp, "tb375fc-audio");
static LCK_MTX_DECLARE(af_lock, &af_lck_grp);
static LCK_MTX_DECLARE(a_i2c_lock, &af_lck_grp);
static int16_t af_fifo[AF_FIFO_FRAMES * 2];
static uint64_t af_head, af_tail, af_accepted, af_refused;
static uint32_t af_peak;
static uint32_t af_atten = 144; /* 144 * 0.125 dB = -18 dB ceiling (buntOS HiFi.conf comfort level) */
static uint32_t af_last_below;
static bool af_last_muted;
static unsigned af_cur_db = 720; /* current hardware attenuation (720 = -90 dB mute) */
static volatile int af_running;
static int af_dumped;
static int af_accept;
static int af_event;

#define AF_COLD_PREFILL     512u   /* 10.67 ms pre-silence cushion on cold wake */
#define AF_MIN_SILENCE_LEAD 256u   /* 5.33 ms safety margin before writing silence */
#define AF_MAX_LEAD         2048u  /* 42.67 ms max real-audio lead in 4096-frame ring */
#define AF_FADE_FRAMES      64u    /* 1.33 ms de-click decay on abrupt stop/underrun */
#define AF_RAMP_STEP_DB     48u    /* 6 dB per 1 ms (vendor aw_dev_fade_in/out) */

static void
af_flush_ring(vm_offset_t ring, unsigned bytes, unsigned slot, unsigned frames)
{
    if (!frames) return;
    unsigned start = (slot * 4u) & ~63u;
    unsigned end = ((slot + frames) * 4u + 63u) & ~63u;
    if (end > bytes) end = bytes;
    FlushPoC_DcacheRegion(ring + start, end - start);
}

static unsigned
af_profile_reg5(unsigned ch, unsigned *init_db)
{
    uint16_t profile = 0x0405;
    const struct a_profile_data *p = &a_profiles[ch];
    for (unsigned i = 0; i < p->nreg; i++)
        if (p->reg[i * 2] == 5) profile = p->reg[i * 2 + 1];
    unsigned init = profile >> 6;
    *init_db = (init >> 6) * 48u + (init & 63u) % 48u;
    return profile & 63u;
}

static void
af_write_db_locked(unsigned extra_db, bool muted)
{
    for (unsigned ch = 0; ch < 4; ch++) {
        unsigned init = 0;
        unsigned low6 = af_profile_reg5(ch, &init);
        unsigned db = muted ? 720u : init + extra_db;
        if (db > 720u) db = 720u;
        uint16_t vol = (uint16_t)(((db / 48u) << 6) | (db % 48u));
        a_checked(0x34 + ch, 5, (uint16_t)(low6 | (vol << 6)));
    }
}

static uint32_t
af_sink(const int16_t *frames, uint32_t count)
{
    lck_mtx_lock(&af_lock);
    if (!af_accept) { lck_mtx_unlock(&af_lock); return 0; }
    uint32_t room = AF_FIFO_FRAMES - (uint32_t)(af_head - af_tail);
    uint32_t take = count < room ? count : room;
    for (uint32_t i = 0; i < take; i++) {
        unsigned slot = (unsigned)(af_head + i) % AF_FIFO_FRAMES;
        for (unsigned ch = 0; ch < 2; ch++) {
            int32_t value = frames[i * 2 + ch];
            unsigned peak = value < 0 ? -value : value;
            if (peak > af_peak) af_peak = peak;
            af_fifo[slot * 2 + ch] = value;
        }
    }
    af_head += take; af_accepted += take; af_refused += count - take;
    if (take) thread_wakeup((event_t)&af_event);
    lck_mtx_unlock(&af_lock);
    return take;
}

static unsigned
af_effective_atten(unsigned atten)
{
    /* buntOS 0167: stay at -30 dB (240 * 0.125 dB) or lower unless all 4 speakers have valid factory Re. */
    if (!(a_cali_valid[0] && a_cali_valid[1] && a_cali_valid[2] && a_cali_valid[3]) && atten < 240u)
        atten = 240u;
    if (atten > 576u) atten = 576u;
    return atten;
}

static void
af_volume(unsigned below, bool muted)
{
    /* Development ceiling: Music minus af_atten/8 dB (default 144 = -18 dB, or -30 dB if uncalibrated).
     * AW88394 volume: 6dB coarse bits plus 0.125dB fine bits, shifted into SYSCTRL2.
     * Ramp in 6 dB / 1 ms steps (vendor aw_dev_fade_in/out) to prevent pop on unmute/mute. */
    lck_mtx_lock(&a_i2c_lock);
    af_last_below = below;
    af_last_muted = muted;
    unsigned atten = af_effective_atten(af_atten);
    unsigned target = muted ? 720u : atten + below;
    if (target > 720u) target = 720u;
    unsigned cur = af_cur_db;
    while (cur != target) {
        if (cur > target)
            cur = (cur - target > AF_RAMP_STEP_DB) ? (cur - AF_RAMP_STEP_DB) : target;
        else
            cur = (target - cur > AF_RAMP_STEP_DB) ? (cur + AF_RAMP_STEP_DB) : target;
        af_write_db_locked(cur, cur >= 720u);
        if (cur != target) IOSleep(1);
    }
    af_cur_db = target;
    lck_mtx_unlock(&a_i2c_lock);
}

static int
af_sysctl_atten(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    int val = (int)af_atten;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (!err && req->newptr) {
        if (val < 48) val = 48;   /* keep at least -6 dB hardware protection */
        if (val > 576) val = 576;
        af_atten = (uint32_t)val;
        if (af_running && a_bus && !tb_stopping)
            af_volume(af_last_below, af_last_muted);
        printf("tb375fc-afe: atten set to %u (-%u.%03u dB)\n",
            af_atten, af_atten / 8, (af_atten % 8) * 125);
    }
    return err;
}
SYSCTL_PROC(_kern, OID_AUTO, tbamp_atten, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, af_sysctl_atten, "I", "AW88394 ceiling attenuation in 1/8 dB (default 144 = -18 dB)");

static int
af_sysctl_iv(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    char buf[384];
    int pos = 0;
    if (!af_running || !a_bus || tb_stopping) {
        snprintf(buf, sizeof(buf), "inactive");
        return sysctl_handle_string(oidp, buf, sizeof(buf), req);
    }
    lck_mtx_lock(&a_i2c_lock);
    for (unsigned ch = 0; ch < 4; ch++) {
        uint8_t addr = 0x34 + ch;
        uint16_t st = 0, vol = 0, i2s = 0, slot = 0;
        unsigned imax = 0, vmax = 0;
        a_read(addr, 1, &st);
        a_read(addr, 5, &vol);
        a_read(addr, 6, &i2s);
        a_read(addr, 7, &slot);
        for (unsigned k = 0; k < 16; k++) {
            uint16_t is = 0, vs = 0;
            a_read(addr, 0x24, &is);
            a_read(addr, 0x25, &vs);
            int16_t si = (int16_t)is, sv = (int16_t)vs;
            unsigned ai = si < 0 ? (unsigned)-si : (unsigned)si;
            unsigned av = sv < 0 ? (unsigned)-sv : (unsigned)sv;
            if (ai > imax) imax = ai;
            if (av > vmax) vmax = av;
            delay(150);
        }
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,
            "%s0x%x(st=%04x v=%04x r6=%04x r7=%04x Ipk=%u Vpk=%u)",
            ch ? " " : "", addr, st, vol, i2s, slot, imax, vmax);
    }
    lck_mtx_unlock(&a_i2c_lock);
    return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}
SYSCTL_PROC(_kern, OID_AUTO, tbamp_iv, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, af_sysctl_iv, "A", "Live AW88394 status/slot/I/V feedback for 0x34..0x37");

static int
af_sysctl_prot(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    char buf[384];
    unsigned ncal = a_cali_valid[0] + a_cali_valid[1] + a_cali_valid[2] + a_cali_valid[3];
    unsigned ncrc = a_crc_ok[0] + a_crc_ok[1] + a_crc_ok[2] + a_crc_ok[3];
    snprintf(buf, sizeof(buf),
        "cal=%u/4 crc=%u/4 atten=%u re=[%u,%u,%u,%u] vcalb=[%04x,%04x,%04x,%04x] vbat=[%u,%u,%u,%u]mV vmax=[%d,%d,%d,%d]",
        ncal, ncrc, af_effective_atten(af_atten),
        a_cali_re_applied[0], a_cali_re_applied[1], a_cali_re_applied[2], a_cali_re_applied[3],
        a_vcalb_applied[0], a_vcalb_applied[1], a_vcalb_applied[2], a_vcalb_applied[3],
        a_mon_vbat_mv[0], a_mon_vbat_mv[1], a_mon_vbat_mv[2], a_mon_vbat_mv[3],
        a_mon_vmax_delta[0], a_mon_vmax_delta[1], a_mon_vmax_delta[2], a_mon_vmax_delta[3]);
    return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}
SYSCTL_PROC(_kern, OID_AUTO, tbamp_prot, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, af_sysctl_prot, "A", "AW88394 calibration/CRC/VBAT-Vmax protection status");

/* tbafe_dump=1: once, while PCM is flowing, the whole AFE block and the four amplifiers' registers,
 * in the layout of LOS's regmap/sysfs dumps (work/evidence/audio-20261116/los-playing*.txt). */
static void
af_dump(vm_offset_t afe)
{
    for (unsigned o = 0; o < 0x7940; o += 32) {
        printf("tb375fc-afe: R %04x: %08x %08x %08x %08x %08x %08x %08x %08x\n", o,
            af_rd(afe, o), af_rd(afe, o + 4), af_rd(afe, o + 8), af_rd(afe, o + 12),
            af_rd(afe, o + 16), af_rd(afe, o + 20), af_rd(afe, o + 24), af_rd(afe, o + 28));
        if ((o & 0x1ff) == 0x1e0) IOSleep(2);
    }
    for (unsigned ch = 0; ch < 4; ch++)
        for (unsigned r = 0; r < 0x80; r += 8) {
            uint16_t v[8] = {0};
            for (unsigned i = 0; i < 8; i++) a_read(0x34 + ch, r + i, &v[i]);
            printf("tb375fc-afe: A %x %02x: %04x %04x %04x %04x %04x %04x %04x %04x\n", 0x34 + ch, r,
                v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        }
}

static void
af_zero_window(vm_offset_t ring, unsigned bytes, unsigned nframes, uint64_t from, uint64_t to,
    int16_t *last_l, int16_t *last_r)
{
    int32_t fl = *last_l, fr = *last_r;
    unsigned fade = (fl || fr) ? AF_FADE_FRAMES : 0;
    *last_l = *last_r = 0;
    while (from < to) {
        unsigned chunk = (unsigned)(to - from);
        unsigned slot = (unsigned)(from % nframes);
        if (chunk > 256u) chunk = 256u;
        if (chunk > nframes - slot) chunk = nframes - slot;
        int16_t *dst = (int16_t *)ring + slot * 2;
        for (unsigned i = 0; i < chunk; i++) {
            if (fade) {
                fade--;
                dst[i * 2] = (int16_t)((fl * (int32_t)fade) / (int32_t)AF_FADE_FRAMES);
                dst[i * 2 + 1] = (int16_t)((fr * (int32_t)fade) / (int32_t)AF_FADE_FRAMES);
            } else {
                dst[i * 2] = dst[i * 2 + 1] = 0;
            }
        }
        af_flush_ring(ring, bytes, slot, chunk);
        from += chunk;
    }
}

static void
af_stream(vm_offset_t afe, vm_offset_t ring, uint64_t pa, unsigned bytes)
{
    unsigned nframes = bytes / 4;
    uint64_t consumed = 0, produced = AF_COLD_PREFILL, sent = 0;
    unsigned last = 0, underruns = 0, silent_frames = nframes;
    uint64_t report_at = b_uptime_ms() + 5000, volume_at = 0, monitor_at = b_uptime_ms() + TBA_MON_PERIOD_MS;
    uint32_t volume_gen = 0;
    int silent_ring = 1;
    int16_t last_l = 0, last_r = 0;
    uint32_t low0 = af_rd(afe, 0x444c);
    unsigned cur0 = (low0 - (uint32_t)pa) / 4;
    if (cur0 < nframes) { last = cur0; consumed = cur0; }
    lck_mtx_lock(&af_lock);
    af_head = af_tail = af_accepted = af_refused = 0;
    af_peak = 0; af_accept = 1;
    lck_mtx_unlock(&af_lock);
    uint32_t atten_arg = af_atten;
    PE_parse_boot_argn("tbamp_atten", &atten_arg, sizeof(atten_arg));
    if (atten_arg >= 48 && atten_arg <= 576) af_atten = atten_arg;
    af_running = 1;
    hakios_audio_set_sink("TB375FC MT6897 DL0 -> I2S4 -> AW88394", af_sink);
    printf("tb375fc-afe: CoreAudio sink ready rate=48000 S16LE stereo ring_frames=%u prefill=%u max_lead=%u atten=%u(-%u.%03udB)\n",
        nframes, AF_COLD_PREFILL, AF_MAX_LEAD, af_atten, af_atten / 8, (af_atten % 8) * 125);
    af_volume(0, false);
    while (!tb_stopping) {
        uint64_t now = b_uptime_ms();
        uint32_t low = af_rd(afe, 0x444c);
        unsigned cur = (low - (uint32_t)pa) / 4;
        if (cur >= nframes) { IOSleep(2); continue; }
        consumed += (cur + nframes - last) % nframes;
        last = cur;
        lck_mtx_lock(&af_lock);
        uint64_t avail = af_head - af_tail;
        lck_mtx_unlock(&af_lock);
        if (avail) {
            if (silent_ring) {
                produced = consumed + AF_COLD_PREFILL;
                silent_ring = 0;
                silent_frames = 0;
            } else if (produced < consumed + 64u) {
                af_zero_window(ring, bytes, nframes, consumed + 128u, consumed + AF_COLD_PREFILL, &last_l, &last_r);
                produced = consumed + AF_COLD_PREFILL;
                underruns++;
            }
            while (produced < consumed + AF_MAX_LEAD) {
                unsigned chunk = (unsigned)(consumed + AF_MAX_LEAD - produced);
                unsigned slot = (unsigned)(produced % nframes);
                if (chunk > 256u) chunk = 256u;
                if (chunk > nframes - slot) chunk = nframes - slot;
                int16_t *dst = (int16_t *)ring + slot * 2;
                unsigned got = 0;
                lck_mtx_lock(&af_lock);
                while (got < chunk && af_tail < af_head) {
                    unsigned src = (unsigned)(af_tail++ % AF_FIFO_FRAMES);
                    int16_t sl = af_fifo[src * 2], sr = af_fifo[src * 2 + 1];
                    dst[got * 2] = sl; dst[got * 2 + 1] = sr;
                    last_l = sl; last_r = sr;
                    got++; sent++;
                }
                lck_mtx_unlock(&af_lock);
                if (!got) break;
                af_flush_ring(ring, bytes, slot, got);
                produced += got;
                silent_frames = 0;
                if (got < chunk) break;
            }
        }
        if (!silent_ring) {
            if (produced < consumed + 64u) {
                af_zero_window(ring, bytes, nframes, consumed + 128u, consumed + AF_COLD_PREFILL, &last_l, &last_r);
                produced = consumed + AF_COLD_PREFILL;
                silent_frames += AF_COLD_PREFILL - 128u;
                underruns++;
            }
            lck_mtx_lock(&af_lock);
            uint64_t rem = af_head - af_tail;
            lck_mtx_unlock(&af_lock);
            /* Only pad zeros when FIFO is empty AND DMA is approaching produced (avoid cold-start gap). */
            if (!rem && produced < consumed + AF_MIN_SILENCE_LEAD) {
                uint64_t target = consumed + AF_COLD_PREFILL;
                uint64_t pad = target - produced;
                af_zero_window(ring, bytes, nframes, produced, target, &last_l, &last_r);
                produced = target;
                silent_frames += (unsigned)pad;
                if (silent_frames >= nframes) {
                    silent_frames = nframes;
                    silent_ring = 1;
                }
            }
        }
        if (now >= volume_at) {
            uint32_t below = 0, generation = 0;
            bool muted = false;
            if (hakios_audio_volume(&below, &muted, &generation) && generation != volume_gen) {
                af_volume(below, muted);
                volume_gen = generation;
                printf("tb375fc-afe: volume generation=%u below=%u muted=%u\n", generation, below, muted);
            }
            volume_at = now + 200;
        }
        if (now >= monitor_at) {
            lck_mtx_lock(&a_i2c_lock);
            for (unsigned ch = 0; ch < 4 && !tb_stopping; ch++)
                a_monitor_update_ch(ch, 0);
            lck_mtx_unlock(&a_i2c_lock);
            monitor_at = now + TBA_MON_PERIOD_MS;
        }
        if (now >= report_at) {
            lck_mtx_lock(&af_lock);
            uint64_t queued = af_head - af_tail, accepted = af_accepted, refused = af_refused;
            uint32_t peak = af_peak; af_peak = 0; /* per report window: shows software volume scaling */
            lck_mtx_unlock(&af_lock);
            printf("tb375fc-afe: stream accepted=%llu sent=%llu refused=%llu queued=%llu peak=%u DMA=%llu underruns=%u\n",
                accepted, sent, refused, queued, peak, consumed, underruns);
            if (peak > 1000 && !af_dumped) {
                uint32_t want = 0; PE_parse_boot_argn("tbafe_dump", &want, sizeof(want));
                af_dumped = 1; if (want) af_dump(afe);
            }
            report_at = now + 5000;
        }
        lck_mtx_lock(&af_lock);
        int sleep_now = (af_head == af_tail && !tb_stopping);
        if (sleep_now) {
            uint32_t wait_ms = silent_ring ? (tb_display_awake ? 50u : 200u) : 2u;
            assert_wait_timeout((event_t)&af_event, THREAD_UNINT, wait_ms, NSEC_PER_MSEC);
        }
        lck_mtx_unlock(&af_lock);
        if (sleep_now) thread_block(THREAD_CONTINUE_NULL);
        else IOSleep(2);
    }
    af_running = 0;
    hakios_audio_set_sink("none (TB375FC stopped)", NULL);
    lck_mtx_lock(&af_lock); af_accept = 0; lck_mtx_unlock(&af_lock);
    af_volume(0, true); /* fade out smoothly to -90 dB before HMUTE/AMPPD */
    printf("tb375fc-afe: stream stopped accepted=%llu sent=%llu refused=%llu underruns=%u\n",
        af_accepted, sent, af_refused, underruns);
}
