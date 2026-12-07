/*
 * vt-venc-test.m: End-to-end iPadOS VideoToolbox HW encode + HW decode + AVAssetWriter test.
 * Tests VTCompressionSession (H.264 1080p, HEVC 1080p, HEVC 4K) -> VTDecompressionSession loopback
 * and AVAssetWriter MP4 recording + AVAssetReader verification.
 */
#import <AVFoundation/AVFoundation.h>
#import <CoreFoundation/CoreFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static double now_ms(void) {
    static mach_timebase_info_data_t tb;
    if (!tb.denom) mach_timebase_info(&tb);
    return (double)mach_absolute_time() * (double)tb.numer / ((double)tb.denom * 1e6);
}

static CVPixelBufferRef make_smpte_nv12(int w, int h, int frame_idx) {
    static const uint8_t bar_y[8] = { 235, 210, 170, 145, 106,  81,  41,  16 };
    static const uint8_t bar_u[8] = { 128,  16, 166,  54, 202,  90, 240, 128 };
    static const uint8_t bar_v[8] = { 128, 146,  16,  34, 222, 240, 110, 128 };
    CVPixelBufferRef pb = NULL;
    NSDictionary *attrs = @{ (id)kCVPixelBufferIOSurfacePropertiesKey : @{} };
    CVReturn cr = CVPixelBufferCreate(kCFAllocatorDefault, w, h,
        kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, (__bridge CFDictionaryRef)attrs, &pb);
    if (cr != kCVReturnSuccess || !pb) return NULL;
    CVPixelBufferLockBaseAddress(pb, 0);
    uint8_t *y_base  = CVPixelBufferGetBaseAddressOfPlane(pb, 0);
    size_t   y_bpr   = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
    uint8_t *uv_base = CVPixelBufferGetBaseAddressOfPlane(pb, 1);
    size_t   uv_bpr  = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
    int shift = (frame_idx * 40) % w;
    for (int y = 0; y < h; y++) {
        uint8_t *row = y_base + (size_t)y * y_bpr;
        for (int x = 0; x < w; x++) {
            int b = (((x + shift) % w) * 8) / w;
            row[x] = bar_y[b & 7];
        }
    }
    for (int y = 0; y < h / 2; y++) {
        uint8_t *row = uv_base + (size_t)y * uv_bpr;
        for (int x = 0; x < w; x += 2) {
            int b = (((x + shift) % w) * 8) / w;
            row[x]     = bar_u[b & 7];
            row[x + 1] = bar_v[b & 7];
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, 0);
    return pb;
}

struct enc_ctx {
    int count;
    int keys;
    size_t tot_bytes;
    int errs;
    NSMutableArray *samples;
};

static void enc_cb(void *refcon, void *srcRef, OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sbuf) {
    (void)srcRef; (void)flags;
    struct enc_ctx *c = (struct enc_ctx *)refcon;
    if (status != noErr || !sbuf) {
        c->errs++;
        fprintf(stderr, "  enc_cb ERROR st=%d\n", (int)status);
        return;
    }
    CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sbuf);
    size_t sz = bb ? CMBlockBufferGetDataLength(bb) : 0;
    c->count++;
    c->tot_bytes += sz;
    CFArrayRef att = CMSampleBufferGetSampleAttachmentsArray(sbuf, false);
    BOOL not_sync = NO;
    if (att && CFArrayGetCount(att) > 0) {
        CFDictionaryRef d = CFArrayGetValueAtIndex(att, 0);
        if (d && CFDictionaryGetValue(d, kCMSampleAttachmentKey_NotSync) == kCFBooleanTrue)
            not_sync = YES;
    }
    if (!not_sync) c->keys++;
    if (c->samples) {
        [c->samples addObject:(__bridge id)sbuf];
    }
}

struct dec_ctx {
    int count;
    int errs;
    int out_w, out_h;
};

static void dec_cb(void *refcon, void *srcRef, OSStatus status, VTDecodeInfoFlags flags,
                   CVImageBufferRef img, CMTime pts, CMTime dur) {
    (void)srcRef; (void)flags; (void)pts; (void)dur;
    struct dec_ctx *d = (struct dec_ctx *)refcon;
    if (status != noErr || !img) { d->errs++; return; }
    d->count++;
    d->out_w = (int)CVPixelBufferGetWidth(img);
    d->out_h = (int)CVPixelBufferGetHeight(img);
}

static int run_vt_test(const char *label, CMVideoCodecType codec, int w, int h, int nframes, BOOL do_loopback) {
    struct enc_ctx ectx = {0};
    if (do_loopback) ectx.samples = [NSMutableArray array];

    VTCompressionSessionRef sess = NULL;
    OSStatus st = VTCompressionSessionCreate(kCFAllocatorDefault, w, h, codec, NULL, NULL,
        kCFAllocatorDefault, enc_cb, &ectx, &sess);
    if (st != noErr || !sess) {
        printf("FAIL [%s]: VTCompressionSessionCreate st=%d\n", label, (int)st);
        return 1;
    }

    int32_t fps = 30;
    int32_t bps = (w >= 3840) ? 20000000 : 8000000;
    CFNumberRef n_fps = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &fps);
    CFNumberRef n_bps = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &bps);
    VTSessionSetProperty(sess, kVTCompressionPropertyKey_ExpectedFrameRate, n_fps);
    VTSessionSetProperty(sess, kVTCompressionPropertyKey_AverageBitRate, n_bps);
    VTSessionSetProperty(sess, kVTCompressionPropertyKey_MaxKeyFrameInterval, n_fps);
    VTSessionSetProperty(sess, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
    CFRelease(n_fps); CFRelease(n_bps);

    CFTypeRef hw_val = NULL;
    OSStatus hst = VTSessionCopyProperty(sess, CFSTR("UsingHardwareAcceleratedVideoEncoder"), kCFAllocatorDefault, &hw_val);
    BOOL is_hw = (hst == noErr && hw_val == kCFBooleanTrue);
    if (hw_val) CFRelease(hw_val);

    st = VTCompressionSessionPrepareToEncodeFrames(sess);
    if (st != noErr) {
        printf("FAIL [%s]: PrepareToEncodeFrames st=%d\n", label, (int)st);
        VTCompressionSessionInvalidate(sess); CFRelease(sess);
        return 1;
    }

    /* Pre-generate pixel buffers so timing measures pure VT encode speed */
    CVPixelBufferRef *pbs = calloc((size_t)nframes, sizeof(CVPixelBufferRef));
    for (int i = 0; i < nframes; i++) pbs[i] = make_smpte_nv12(w, h, i);

    double t0 = now_ms();
    for (int i = 0; i < nframes; i++) {
        CMTime pts = CMTimeMake(i, 30);
        CMTime dur = CMTimeMake(1, 30);
        st = VTCompressionSessionEncodeFrame(sess, pbs[i], pts, dur, NULL, NULL, NULL);
        if (st != noErr) {
            printf("FAIL [%s]: EncodeFrame[%d] st=%d\n", label, i, (int)st);
            ectx.errs++;
        }
    }
    VTCompressionSessionCompleteFrames(sess, kCMTimeInvalid);
    double dt = now_ms() - t0;

    for (int i = 0; i < nframes; i++) if (pbs[i]) CVPixelBufferRelease(pbs[i]);
    free(pbs);
    VTCompressionSessionInvalidate(sess);
    CFRelease(sess);

    printf("VT-ENC [%s] %dx%d hw=%d frames=%d/%d keys=%d bytes=%zu errs=%d wall=%.1fms (%.1f fps)\n",
        label, w, h, is_hw ? 1 : 0, ectx.count, nframes, ectx.keys, ectx.tot_bytes, ectx.errs,
        dt, ectx.count > 0 ? (ectx.count * 1000.0 / dt) : 0.0);

    if (ectx.count != nframes || ectx.errs > 0 || !is_hw) return 1;

    if (do_loopback && ectx.samples.count > 0) {
        CMSampleBufferRef s0 = (__bridge CMSampleBufferRef)ectx.samples[0];
        CMFormatDescriptionRef fdesc = CMSampleBufferGetFormatDescription(s0);
        struct dec_ctx dctx = {0};
        VTDecompressionOutputCallbackRecord dcb = { dec_cb, &dctx };
        VTDecompressionSessionRef dsess = NULL;
        OSStatus dst = VTDecompressionSessionCreate(kCFAllocatorDefault, fdesc, NULL, NULL, &dcb, &dsess);
        if (dst != noErr || !dsess) {
            printf("FAIL [%s] VT-DEC loopback create st=%d\n", label, (int)dst);
            return 1;
        }
        CFTypeRef dhw = NULL;
        VTSessionCopyProperty(dsess, CFSTR("UsingHardwareAcceleratedVideoDecoder"), kCFAllocatorDefault, &dhw);
        BOOL dec_hw = (dhw == kCFBooleanTrue);
        if (dhw) CFRelease(dhw);
        for (id obj in ectx.samples) {
            VTDecodeInfoFlags df = 0;
            VTDecompressionSessionDecodeFrame(dsess, (__bridge CMSampleBufferRef)obj, 0, NULL, &df);
        }
        VTDecompressionSessionWaitForAsynchronousFrames(dsess);
        VTDecompressionSessionInvalidate(dsess);
        CFRelease(dsess);
        printf("  VT-DEC LOOPBACK [%s] hw=%d decoded=%d/%lu out=%dx%d errs=%d\n",
            label, dec_hw ? 1 : 0, dctx.count, (unsigned long)ectx.samples.count,
            dctx.out_w, dctx.out_h, dctx.errs);
        if (dctx.count < nframes || dctx.errs > 0 || dctx.out_w != w || dctx.out_h != h) return 1;
    }
    return 0;
}

static int run_avassetwriter_test(const char *path) {
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
        [[NSFileManager defaultManager] removeItemAtURL:url error:nil];
        NSError *err = nil;
        AVAssetWriter *writer = [AVAssetWriter assetWriterWithURL:url fileType:AVFileTypeMPEG4 error:&err];
        if (!writer || err) {
            printf("FAIL [AVAssetWriter]: init err=%s\n", [[err description] UTF8String]);
            return 1;
        }
        NSDictionary *settings = @{
            AVVideoCodecKey : AVVideoCodecTypeHEVC,
            AVVideoWidthKey : @1920,
            AVVideoHeightKey : @1080,
            AVVideoCompressionPropertiesKey : @{ AVVideoAverageBitRateKey : @8000000 },
        };
        AVAssetWriterInput *inp = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:settings];
        inp.expectsMediaDataInRealTime = NO;
        NSDictionary *pbAttrs = @{
            (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
            (id)kCVPixelBufferWidthKey : @1920,
            (id)kCVPixelBufferHeightKey : @1080,
        };
        AVAssetWriterInputPixelBufferAdaptor *adapt =
            [AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:inp
                sourcePixelBufferAttributes:pbAttrs];
        [writer addInput:inp];
        if (![writer startWriting]) {
            printf("FAIL [AVAssetWriter]: startWriting err=%s\n", [[writer.error description] UTF8String]);
            return 1;
        }
        [writer startSessionAtSourceTime:kCMTimeZero];

        int nframes = 15;
        double t0 = now_ms();
        for (int i = 0; i < nframes; i++) {
            while (!inp.readyForMoreMediaData) usleep(1000);
            CVPixelBufferRef pb = make_smpte_nv12(1920, 1080, i);
            BOOL ok = [adapt appendPixelBuffer:pb withPresentationTime:CMTimeMake(i, 30)];
            CVPixelBufferRelease(pb);
            if (!ok) {
                printf("FAIL [AVAssetWriter]: append[%d] err=%s\n", i, [[writer.error description] UTF8String]);
                return 1;
            }
        }
        [inp markAsFinished];
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        [writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(sem); }];
        dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 10LL * NSEC_PER_SEC));
        double dt = now_ms() - t0;

        if (writer.status != AVAssetWriterStatusCompleted) {
            printf("FAIL [AVAssetWriter]: status=%ld err=%s\n", (long)writer.status, [[writer.error description] UTF8String]);
            return 1;
        }
        NSDictionary *fattrs = [[NSFileManager defaultManager] attributesOfItemAtPath:url.path error:nil];
        unsigned long long fsz = [fattrs fileSize];

        /* Read back with AVAssetReader to prove full MP4 container + HEVC decode compliance */
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url options:nil];
        AVAssetTrack *track = [[asset tracksWithMediaType:AVMediaTypeVideo] firstObject];
        AVAssetReader *reader = [AVAssetReader assetReaderWithAsset:asset error:&err];
        AVAssetReaderTrackOutput *out = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track
            outputSettings:@{ (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) }];
        [reader addOutput:out];
        [reader startReading];
        int read_frames = 0;
        CMSampleBufferRef sb = NULL;
        while ((sb = [out copyNextSampleBuffer]) != NULL) {
            read_frames++;
            CFRelease(sb);
        }
        printf("AVAssetWriter PASS: %s size=%llu B wrote=%d readback=%d wall=%.1fms\n",
            path, fsz, nframes, read_frames, dt);
        return (read_frames == nframes && fsz > 1024) ? 0 : 1;
    }
}

int main(void) {
    @autoreleasepool {
        int fails = 0;
        fails += run_vt_test("H264-1080p", kCMVideoCodecType_H264, 1920, 1080, 15, YES);
        fails += run_vt_test("HEVC-1080p", kCMVideoCodecType_HEVC, 1920, 1080, 15, YES);
        fails += run_vt_test("HEVC-4K",    kCMVideoCodecType_HEVC, 3840, 2160, 10, NO);
        fails += run_avassetwriter_test("/var/tmp/vt_hevc_1080p.mp4");
        printf("SUMMARY: %s (fails=%d)\n", fails == 0 ? "ALL PASS" : "FAILED", fails);
        return fails ? 1 : 0;
    }
}
