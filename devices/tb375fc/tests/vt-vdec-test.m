/*
 * vt-vdec-test.m: Real iPadOS VideoToolbox (VTDecompressionSession) and
 * AVFoundation (AVAssetReader) hardware video decode benchmark & bit-exact
 * verification through mediaserverd -> MT6897 VCP+VDEC (/dev/hakios-vdec).
 *
 * Usage:
 *   vt-vdec-test vt <h264|hevc|vp9|av1> <stream.au> [ref.crc] [w h]
 *   vt-vdec-test av <movie.mp4>
 */
#import <AVFoundation/AVFoundation.h>
#import <CoreFoundation/CoreFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t crc_tab[256];
static void crc_init(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int b = 0; b < 8; b++) c = (c & 1u) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
        crc_tab[i] = c;
    }
}
static uint32_t crc32_plane(const uint8_t *base, size_t stride, size_t w, size_t h) {
    uint32_t c = 0xffffffffu;
    for (size_t r = 0; r < h; r++) {
        const uint8_t *p = base + r * stride;
        for (size_t x = 0; x < w; x++) c = crc_tab[(c ^ p[x]) & 0xffu] ^ (c >> 8);
    }
    return c ^ 0xffffffffu;
}

static double now_ms(void) {
    static mach_timebase_info_data_t tb;
    if (tb.denom == 0) mach_timebase_info(&tb);
    return (double)mach_absolute_time() * tb.numer / tb.denom / 1e6;
}

/* ---- Annex-B NALU parser ---- */
struct nal { const uint8_t *p; size_t n; };
static size_t split_annexb(const uint8_t *buf, size_t len, struct nal *out, size_t max_out) {
    size_t cnt = 0, i = 0;
    while (i + 3 < len && cnt < max_out) {
        size_t sc = 0;
        if (buf[i] == 0 && buf[i+1] == 0 && buf[i+2] == 1) sc = 3;
        else if (i + 4 < len && buf[i] == 0 && buf[i+1] == 0 && buf[i+2] == 0 && buf[i+3] == 1) sc = 4;
        else { i++; continue; }
        size_t start = i + sc;
        size_t j = start;
        while (j + 3 < len) {
            if (buf[j] == 0 && buf[j+1] == 0 &&
                (buf[j+2] == 1 || (buf[j+2] == 0 && j + 4 <= len && buf[j+3] == 1)))
                break;
            j++;
        }
        if (j + 3 >= len) j = len;
        out[cnt].p = buf + start;
        out[cnt].n = j - start;
        cnt++;
        i = j;
    }
    return cnt;
}

struct vt_ctx {
    uint32_t exp_y[256], exp_uv[256];
    int n_ref;
    int decoded;
    int exact;
    int mismatch;
    int errors;
    int iosurface_cnt;
    size_t last_w, last_h;
};

static void vt_callback(void *refcon, void *sourceFrameRefCon, OSStatus status,
                        VTDecodeInfoFlags infoFlags, CVImageBufferRef imageBuffer,
                        CMTime pts, CMTime duration) {
    (void)sourceFrameRefCon; (void)pts; (void)duration;
    struct vt_ctx *ctx = (struct vt_ctx *)refcon;
    if (status != noErr || !imageBuffer) {
        ctx->errors++;
        if (ctx->errors <= 5)
            fprintf(stderr, "vt-cb: err=%d flags=0x%x pb=%p\n", (int)status, (unsigned)infoFlags, imageBuffer);
        return;
    }
    if (CVPixelBufferGetIOSurface(imageBuffer) != NULL) ctx->iosurface_cnt++;
    CVPixelBufferLockBaseAddress(imageBuffer, kCVPixelBufferLock_ReadOnly);
    size_t w = CVPixelBufferGetWidth(imageBuffer);
    size_t h = CVPixelBufferGetHeight(imageBuffer);
    ctx->last_w = w; ctx->last_h = h;
    const uint8_t *yp = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(imageBuffer, 0);
    const uint8_t *uvp = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(imageBuffer, 1);
    size_t ystr = CVPixelBufferGetBytesPerRowOfPlane(imageBuffer, 0);
    size_t uvstr = CVPixelBufferGetBytesPerRowOfPlane(imageBuffer, 1);
    int idx = ctx->decoded++;
    if (ctx->n_ref > 0 && idx < ctx->n_ref && yp && uvp) {
        uint32_t yc = crc32_plane(yp, ystr, w, h);
        uint32_t uvc = crc32_plane(uvp, uvstr, w, h / 2);
        if (yc == ctx->exp_y[idx] && uvc == ctx->exp_uv[idx]) {
            ctx->exact++;
        } else {
            ctx->mismatch++;
            if (ctx->mismatch <= 3)
                fprintf(stderr, "vt-cb: f#%d MISMATCH %zux%zu Y=0x%08x(exp 0x%08x) UV=0x%08x(exp 0x%08x)\n",
                        idx, w, h, yc, ctx->exp_y[idx], uvc, ctx->exp_uv[idx]);
        }
    }
    CVPixelBufferUnlockBaseAddress(imageBuffer, kCVPixelBufferLock_ReadOnly);
}

static int run_vt_test(const char *codec_name, const char *au_path, const char *ref_path, int opt_w, int opt_h) {
    FILE *f = fopen(au_path, "rb");
    if (!f) { perror(au_path); return 1; }

    struct vt_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    if (ref_path && strcmp(ref_path, "-") != 0) {
        FILE *rf = fopen(ref_path, "r");
        if (rf) {
            unsigned y, uv;
            while (ctx.n_ref < 256 && fscanf(rf, "%x %x", &y, &uv) == 2) {
                ctx.exp_y[ctx.n_ref] = y;
                ctx.exp_uv[ctx.n_ref] = uv;
                ctx.n_ref++;
            }
            fclose(rf);
        }
    }

    /* Read all AUs */
    uint8_t *aus[256];
    uint32_t au_lens[256];
    int n_au = 0;
    while (n_au < 256) {
        uint32_t len = 0;
        if (fread(&len, 4, 1, f) != 1) break;
        aus[n_au] = malloc(len);
        if (!aus[n_au] || fread(aus[n_au], 1, len, f) != len) break;
        au_lens[n_au] = len;
        n_au++;
    }
    fclose(f);
    if (n_au == 0) { fprintf(stderr, "no AUs in %s\n", au_path); return 1; }

    CMVideoFormatDescriptionRef fmt = NULL;
    OSStatus st = noErr;
    int is_h264 = strcmp(codec_name, "h264") == 0;
    int is_hevc = strcmp(codec_name, "hevc") == 0;
    int is_vp9  = strcmp(codec_name, "vp9")  == 0;
    int is_av1  = strcmp(codec_name, "av1")  == 0;

    if (is_h264) {
        struct nal nals[64];
        size_t nn = split_annexb(aus[0], au_lens[0], nals, 64);
        const uint8_t *ps[8]; size_t psz[8]; size_t nps = 0;
        for (size_t i = 0; i < nn && nps < 8; i++) {
            uint8_t nt = nals[i].p[0] & 0x1f;
            if (nt == 7 || nt == 8) { ps[nps] = nals[i].p; psz[nps] = nals[i].n; nps++; }
        }
        st = CMVideoFormatDescriptionCreateFromH264ParameterSets(kCFAllocatorDefault, nps, ps, psz, 4, &fmt);
    } else if (is_hevc) {
        struct nal nals[64];
        size_t nn = split_annexb(aus[0], au_lens[0], nals, 64);
        const uint8_t *ps[8]; size_t psz[8]; size_t nps = 0;
        for (size_t i = 0; i < nn && nps < 8; i++) {
            uint8_t nt = (nals[i].p[0] >> 1) & 0x3f;
            if (nt == 32 || nt == 33 || nt == 34) { ps[nps] = nals[i].p; psz[nps] = nals[i].n; nps++; }
        }
        st = CMVideoFormatDescriptionCreateFromHEVCParameterSets(kCFAllocatorDefault, nps, ps, psz, 4, NULL, &fmt);
    } else if (is_vp9 || is_av1) {
        uint32_t fcc = is_vp9 ? 'vp09' : 'av01';
        int w = opt_w > 0 ? opt_w : 1920;
        int h = opt_h > 0 ? opt_h : 1080;
        st = CMVideoFormatDescriptionCreate(kCFAllocatorDefault, fcc, w, h, NULL, &fmt);
    } else {
        fprintf(stderr, "unknown codec %s\n", codec_name);
        return 1;
    }

    if (st != noErr || !fmt) {
        fprintf(stderr, "CMVideoFormatDescriptionCreate failed st=%d\n", (int)st);
        return 1;
    }

    /* Request NV12 ('420v') IOSurface-backed pixel buffers */
    int32_t pf = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    CFNumberRef n_pf = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &pf);
    CFDictionaryRef empty = CFDictionaryCreate(kCFAllocatorDefault, NULL, NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const void *dk[] = { kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferIOSurfacePropertiesKey };
    const void *dv[] = { n_pf, empty };
    CFDictionaryRef dst_attrs = CFDictionaryCreate(kCFAllocatorDefault, dk, dv, 2,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

    /* Allow VP9 if needed; leave hardware selection completely default! */
    CFMutableDictionaryRef spec = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (is_vp9) {
        CFDictionarySetValue(spec, CFSTR("AllowAlternateDecoderSelection"), kCFBooleanTrue);
    }

    VTDecompressionOutputCallbackRecord cb = { vt_callback, &ctx };
    VTDecompressionSessionRef sess = NULL;
    double t_create0 = now_ms();
    st = VTDecompressionSessionCreate(kCFAllocatorDefault, fmt, spec, dst_attrs, &cb, &sess);
    double t_create_ms = now_ms() - t_create0;
    CFRelease(spec);
    CFRelease(dst_attrs);
    CFRelease(empty);
    CFRelease(n_pf);

    if (st != noErr || !sess) {
        fprintf(stderr, "VTDecompressionSessionCreate(%s) FAILED st=%d\n", codec_name, (int)st);
        CFRelease(fmt);
        return 1;
    }

    CFBooleanRef hw_val = NULL;
    OSStatus hw_st = VTSessionCopyProperty(sess, CFSTR("UsingHardwareAcceleratedVideoDecoder"),
                                           kCFAllocatorDefault, &hw_val);
    int hw_accel = (hw_st == noErr && hw_val == kCFBooleanTrue) ? 1 : 0;
    if (hw_val) CFRelease(hw_val);

    double t0 = now_ms();
    for (int i = 0; i < n_au; i++) {
        uint8_t *payload = NULL;
        size_t payload_len = 0;
        if (is_h264 || is_hevc) {
            struct nal nals[64];
            size_t nn = split_annexb(aus[i], au_lens[i], nals, 64);
            size_t tot = 0;
            for (size_t k = 0; k < nn; k++) {
                uint8_t nt = is_h264 ? (nals[k].p[0] & 0x1f) : ((nals[k].p[0] >> 1) & 0x3f);
                if (is_h264 && (nt == 7 || nt == 8)) continue;
                if (is_hevc && (nt == 32 || nt == 33 || nt == 34)) continue;
                tot += 4 + nals[k].n;
            }
            payload = malloc(tot);
            size_t off = 0;
            for (size_t k = 0; k < nn; k++) {
                uint8_t nt = is_h264 ? (nals[k].p[0] & 0x1f) : ((nals[k].p[0] >> 1) & 0x3f);
                if (is_h264 && (nt == 7 || nt == 8)) continue;
                if (is_hevc && (nt == 32 || nt == 33 || nt == 34)) continue;
                uint32_t nl = (uint32_t)nals[k].n;
                payload[off++] = (nl >> 24) & 0xff;
                payload[off++] = (nl >> 16) & 0xff;
                payload[off++] = (nl >> 8) & 0xff;
                payload[off++] = nl & 0xff;
                memcpy(payload + off, nals[k].p, nl);
                off += nl;
            }
            payload_len = off;
        } else {
            payload = malloc(au_lens[i]);
            memcpy(payload, aus[i], au_lens[i]);
            payload_len = au_lens[i];
        }

        CMBlockBufferRef bb = NULL;
        CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, payload, payload_len,
                                           kCFAllocatorMalloc, NULL, 0, payload_len, 0, &bb);
        CMSampleTimingInfo timing = {
            .duration = CMTimeMake(1, 30),
            .presentationTimeStamp = CMTimeMake(i, 30),
            .decodeTimeStamp = CMTimeMake(i, 30),
        };
        size_t ssz = payload_len;
        CMSampleBufferRef sb = NULL;
        CMSampleBufferCreateReady(kCFAllocatorDefault, bb, fmt, 1, 1, &timing, 1, &ssz, &sb);
        VTDecodeInfoFlags iflags = 0;
        OSStatus dst = VTDecompressionSessionDecodeFrame(sess, sb, 0, NULL, &iflags);
        if (dst != noErr && ctx.errors < 5) {
            fprintf(stderr, "DecodeFrame f#%d st=%d\n", i, (int)dst);
            ctx.errors++;
        }
        CFRelease(sb);
        CFRelease(bb);
    }
    VTDecompressionSessionFinishDelayedFrames(sess);
    VTDecompressionSessionWaitForAsynchronousFrames(sess);
    double dt_ms = now_ms() - t0;

    VTDecompressionSessionInvalidate(sess);
    CFRelease(sess);
    CFRelease(fmt);
    for (int i = 0; i < n_au; i++) free(aus[i]);

    double fps = (ctx.decoded > 0 && dt_ms > 0) ? (ctx.decoded * 1000.0 / dt_ms) : 0.0;
    printf("VT[%s] %zux%zu hw_accel=%d create=%.1fms frames=%d/%d iosurf=%d exact=%d/%d mismatch=%d err=%d time=%.1fms fps=%.1f (%.2fms/f)\n",
           codec_name, ctx.last_w, ctx.last_h, hw_accel, t_create_ms,
           ctx.decoded, n_au, ctx.iosurface_cnt, ctx.exact, ctx.n_ref, ctx.mismatch, ctx.errors,
           dt_ms, fps, ctx.decoded ? (dt_ms / ctx.decoded) : 0.0);
    return (ctx.decoded == n_au && ctx.mismatch == 0 && ctx.errors == 0 && hw_accel == 1) ? 0 : 2;
}

static int run_av_test(const char *mp4_path) {
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:mp4_path]];
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url options:nil];
        NSArray<AVAssetTrack *> *tracks = [asset tracksWithMediaType:AVMediaTypeVideo];
        if (tracks.count == 0) {
            fprintf(stderr, "AV: no video track in %s\n", mp4_path);
            return 1;
        }
        AVAssetTrack *track = tracks[0];
        NSError *err = nil;
        AVAssetReader *reader = [AVAssetReader assetReaderWithAsset:asset error:&err];
        if (!reader) {
            fprintf(stderr, "AV: reader failed: %s\n", err.localizedDescription.UTF8String);
            return 1;
        }
        NSDictionary *settings = @{
            (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
            (id)kCVPixelBufferIOSurfacePropertiesKey: @{},
        };
        AVAssetReaderTrackOutput *out = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:settings];
        out.alwaysCopiesSampleData = NO;
        [reader addOutput:out];
        if (![reader startReading]) {
            fprintf(stderr, "AV: startReading failed: %s\n", reader.error.localizedDescription.UTF8String);
            return 1;
        }
        double t0 = now_ms();
        int frames = 0, iosurf = 0;
        size_t w = 0, h = 0;
        uint32_t first_ycrc = 0, last_ycrc = 0;
        while (1) {
            CMSampleBufferRef sb = [out copyNextSampleBuffer];
            if (!sb) break;
            CVImageBufferRef ib = CMSampleBufferGetImageBuffer(sb);
            if (ib) {
                if (CVPixelBufferGetIOSurface(ib) != NULL) iosurf++;
                CVPixelBufferLockBaseAddress(ib, kCVPixelBufferLock_ReadOnly);
                w = CVPixelBufferGetWidth(ib);
                h = CVPixelBufferGetHeight(ib);
                const uint8_t *yp = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(ib, 0);
                size_t ystr = CVPixelBufferGetBytesPerRowOfPlane(ib, 0);
                if (yp) {
                    uint32_t c = crc32_plane(yp, ystr, w, h);
                    if (frames == 0) first_ycrc = c;
                    last_ycrc = c;
                }
                CVPixelBufferUnlockBaseAddress(ib, kCVPixelBufferLock_ReadOnly);
                frames++;
            }
            CFRelease(sb);
        }
        double dt_ms = now_ms() - t0;
        double fps = (frames > 0 && dt_ms > 0) ? (frames * 1000.0 / dt_ms) : 0.0;
        printf("AV[%s] %zux%zu status=%ld frames=%d iosurf=%d ycrc0=0x%08x ycrcN=0x%08x time=%.1fms fps=%.1f (%.2fms/f)\n",
               mp4_path, w, h, (long)reader.status, frames, iosurf, first_ycrc, last_ycrc, dt_ms, fps,
               frames ? (dt_ms / frames) : 0.0);
        return (reader.status == AVAssetReaderStatusCompleted && frames > 0) ? 0 : 2;
    }
}

int main(int argc, char **argv) {
    crc_init();
    if (argc < 3) {
        fprintf(stderr, "Usage: %s vt <h264|hevc|vp9|av1> <stream.au> [ref.crc] [w h]\n"
                        "       %s av <movie.mp4>\n", argv[0], argv[0]);
        return 1;
    }
    if (strcmp(argv[1], "vt") == 0 && argc >= 4) {
        const char *ref = argc >= 5 ? argv[4] : NULL;
        int w = argc >= 7 ? atoi(argv[5]) : 0;
        int h = argc >= 7 ? atoi(argv[6]) : 0;
        return run_vt_test(argv[2], argv[3], ref, w, h);
    }
    if (strcmp(argv[1], "av") == 0) {
        return run_av_test(argv[2]);
    }
    return 1;
}
