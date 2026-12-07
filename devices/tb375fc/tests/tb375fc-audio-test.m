/* Real audio smoke: raw /dev/hakios-audio, /dev/hakios-mic, or iPadOS AVAudioSession + AudioQueue.
 * Run on device: tb375fc-audio-test raw | queue | mic-raw | record | record-only | loopback | status | plugin
 */
#import <Foundation/Foundation.h>
#import <AVFoundation/AVFoundation.h>
#include <AudioToolbox/AudioToolbox.h>
#include <sys/sysctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static void note(const char *fmt, ...)
{
    char line[512]; va_list ap;
    va_start(ap, fmt); vsnprintf(line, sizeof(line), fmt, ap); va_end(ap);
    puts(line); fflush(stdout);
    sysctlbyname("kern.tbwifi_note", NULL, NULL, line, strlen(line) + 1);
}

static unsigned phase, callbacks, seconds = 4, beep;
static double amplitude = 2500;
static double tone_freq_l = 440.0, tone_freq_r = 660.0;
static int tone_chan_mask = 3; /* bit0 = L, bit1 = R */
static volatile int tone_active = 1;
static void fill(int16_t *p, unsigned frames)
{
    for (unsigned i = 0; i < frames; i++, phase++) {
        if (!tone_active || (beep && (phase / 24000 & 1))) {
            p[i * 2] = 0;
            p[i * 2 + 1] = 0;
        } else {
            p[i * 2] = (tone_chan_mask & 1) ? (int16_t)(amplitude * sin(2 * M_PI * tone_freq_l * phase / 48000)) : 0;
            p[i * 2 + 1] = (tone_chan_mask & 2) ? (int16_t)(amplitude * sin(2 * M_PI * tone_freq_r * phase / 48000)) : 0;
        }
    }
}

static uint64_t rec_callbacks, rec_frames, rec_nonzero;
static uint64_t rec_start_ms, rec_cbs_pre_stop, rec_cbs_post_stop, rec_enq_errs;
static volatile int rec_stopping;
static AudioQueueBufferRef rec_bufs[4];
static double rec_sum_sq, rec_sum;
static int rec_peak;
static volatile int rec_phase; /* 0 = silent baseline, 1 = tone active */
static uint64_t rec_n[2];
static double rec_sq[2], rec_goertzel_re[2], rec_goertzel_im[2];
static int rec_pk[2];

static void rec_callback(void *context, AudioQueueRef q, AudioQueueBufferRef b,
    const AudioTimeStamp *ts, UInt32 npackets, const AudioStreamPacketDescription *desc)
{
    (void)context; (void)desc;
    const int16_t *s = (const int16_t *)b->mAudioData;
    unsigned n = b->mAudioDataByteSize / 2;
    int ph = rec_phase ? 1 : 0;
    int stopping = rec_stopping;
    double w = 2.0 * M_PI * 1000.0 / 48000.0;
    uint64_t cb_idx = ++rec_callbacks;
    if (stopping) rec_cbs_post_stop++; else rec_cbs_pre_stop++;
    int bidx = -1;
    for (int i = 0; i < 4; i++) if (rec_bufs[i] == b) { bidx = i; break; }
    for (unsigned i = 0; i < n; i++) {
        int v = s[i];
        int mag = v < 0 ? -v : v;
        if (mag) rec_nonzero++;
        if (mag > rec_peak) rec_peak = mag;
        rec_sum += v;
        rec_sum_sq += (double)v * (double)v;
        uint64_t idx = rec_n[ph]++;
        rec_sq[ph] += (double)v * (double)v;
        if (mag > rec_pk[ph]) rec_pk[ph] = mag;
        rec_goertzel_re[ph] += (double)v * cos(w * (double)idx);
        rec_goertzel_im[ph] += (double)v * sin(w * (double)idx);
    }
    rec_frames += n;
    OSStatus est = 0;
    if (!stopping) {
        est = AudioQueueEnqueueBuffer(q, b, 0, NULL);
        if (est) rec_enq_errs++;
    }
    if (cb_idx <= 8 || stopping) {
        UInt32 running = 0, rsz = sizeof(running);
        AudioQueueGetProperty(q, kAudioQueueProperty_IsRunning, &running, &rsz);
        note("tb375fc-audio-test: rec_cb#%llu t=%llums buf=%d bytes=%u pkts=%u ts=%.1f stop=%d run=%u reenq=%d",
            (unsigned long long)cb_idx, (unsigned long long)(mono_ms() - rec_start_ms), bidx,
            (unsigned)b->mAudioDataByteSize, (unsigned)npackets, ts ? ts->mSampleTime : -1.0,
            stopping, (unsigned)running, (int)est);
    }
}

static void callback(void *context, AudioQueueRef q, AudioQueueBufferRef b)
{
    (void)context;
    callbacks++;
    fill(b->mAudioData, 4800);
    b->mAudioDataByteSize = 4800 * 4;
    AudioQueueEnqueueBuffer(q, b, 0, NULL);
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc < 2) return 2;
        AVAudioSession *session = [AVAudioSession sharedInstance];
        if (!strcmp(argv[1], "raw")) {
            int fd = open("/dev/hakios-audio", O_WRONLY);
            if (fd < 0) { perror("hakios-audio"); return 1; }
            int16_t data[4800 * 2];
            for (unsigned i = 0; i < 30; i++) {
                fill(data, 4800);
                if (write(fd, data, sizeof(data)) != sizeof(data)) { perror("audio write"); close(fd); return 1; }
                usleep(100000);
            }
            close(fd);
            note("tb375fc-audio-test: raw 144000 stereo frames at 48k written");
            return 0;
        }
        if (!strcmp(argv[1], "plugin")) {
            CFURLRef url = CFURLCreateWithFileSystemPath(NULL,
                CFSTR("/System/Library/Audio/Plug-Ins/HAL/HakiosAudio.driver"), kCFURLPOSIXPathStyle, true);
            CFPlugInRef plugin = CFPlugInCreate(NULL, url);
            CFUUIDRef type = CFUUIDCreateFromString(NULL, CFSTR("443ABAB8-E7B3-491A-B985-BEB9187030DB"));
            CFArrayRef factories = plugin ? CFPlugInFindFactoriesForPlugInTypeInPlugIn(type, plugin) : NULL;
            CFIndex count = factories ? CFArrayGetCount(factories) : 0;
            note("tb375fc-audio-test: CFPlugIn=%p factories=%ld", plugin, (long)count);
            for (CFIndex i = 0; i < count; i++) {
                void *instance = CFPlugInInstanceCreate(NULL, CFArrayGetValueAtIndex(factories, i), type);
                note("tb375fc-audio-test: HAL factory %ld instance=%p", (long)i, instance);
            }
            return count ? 0 : 1;
        }
        NSError *error = nil;
        if (!strcmp(argv[1], "queue") || !strcmp(argv[1], "queue-device") || !strcmp(argv[1], "queue-speaker") ||
            !strcmp(argv[1], "queue-left") || !strcmp(argv[1], "queue-right")) {
            /* queue [seconds [amplitude]]: with an amplitude, half-second beeps for listening tests */
            if (argc > 2) seconds = (unsigned)atoi(argv[2]);
            if (argc > 3) { amplitude = atof(argv[3]); beep = !strcmp(argv[1], "queue"); }
            if (!strcmp(argv[1], "queue-left")) { tone_chan_mask = 1; tone_freq_l = 440.0; }
            else if (!strcmp(argv[1], "queue-right")) { tone_chan_mask = 2; tone_freq_r = 660.0; }
            else { tone_chan_mask = 3; }
            BOOL speaker = !strcmp(argv[1], "queue-speaker");
            BOOL direct = !strcmp(argv[1], "queue-device");
            BOOL ok = [session setCategory:speaker ? AVAudioSessionCategoryPlayAndRecord : AVAudioSessionCategoryPlayback error:&error];
            note("tb375fc-audio-test: session category=%d error=%s", ok, error ? [[error description] UTF8String] : "none");
            error = nil;
            ok = [session setActive:YES error:&error];
            note("tb375fc-audio-test: session active=%d error=%s", ok, error ? [[error description] UTF8String] : "none");
            if (speaker) {
                error = nil;
                ok = [session overrideOutputAudioPort:AVAudioSessionPortOverrideSpeaker error:&error];
                note("tb375fc-audio-test: override speaker=%d error=%s", ok, error ? [[error description] UTF8String] : "none");
            }
            AudioStreamBasicDescription fmt = {.mSampleRate=48000, .mFormatID=kAudioFormatLinearPCM,
                .mFormatFlags=kAudioFormatFlagIsSignedInteger|kAudioFormatFlagIsPacked, .mBytesPerPacket=4,
                .mFramesPerPacket=1, .mBytesPerFrame=4, .mChannelsPerFrame=2, .mBitsPerChannel=16};
            AudioQueueRef q = NULL;
            OSStatus status = AudioQueueNewOutput(&fmt, callback, NULL, NULL, NULL, 0, &q);
            note("tb375fc-audio-test: AudioQueueNewOutput=%d", (int)status);
            if (status) return 1;
            if (direct) {
                CFStringRef uid = CFSTR("Speaker");
                status = AudioQueueSetProperty(q, kAudioQueueProperty_CurrentDevice, &uid, sizeof(uid));
                note("tb375fc-audio-test: AudioQueueSetDevice(Speaker)=%d", (int)status);
            }
            for (unsigned i = 0; i < 3; i++) {
                AudioQueueBufferRef b;
                status = AudioQueueAllocateBuffer(q, 4800 * 4, &b);
                if (status) { AudioQueueDispose(q, true); return 1; }
                callback(NULL, q, b);
            }
            callbacks = 0;
            AudioQueueSetParameter(q, kAudioQueueParam_Volume, 0.8f);
            status = AudioQueueStart(q, NULL);
            note("tb375fc-audio-test: AudioQueueStart=%d route=%s", (int)status, [[[session currentRoute] description] UTF8String]);
            if (!status) {
                if (seconds >= 2) {
                    sleep(1);
                    char ivbuf[384] = {0};
                    size_t ivlen = sizeof(ivbuf) - 1;
                    if (sysctlbyname("kern.tbamp_iv", ivbuf, &ivlen, NULL, 0) == 0)
                        note("tb375fc-audio-test: mid-tone(%s) iv=%s", argv[1], ivbuf);
                    sleep(seconds - 1);
                } else {
                    sleep(seconds);
                }
            }
            AudioQueueStop(q, true);
            AudioQueueDispose(q, true);
            note("tb375fc-audio-test: queue callbacks=%u route=%s", callbacks, [[[session currentRoute] description] UTF8String]);
            [session setActive:NO error:NULL];
            return status ? 1 : 0;
        }
        if (!strcmp(argv[1], "volume") && argc > 2) {
            /* The path the volume keys/HUD use: Celestial's system controller -> VirtualAudio -> HAL 'volm'. */
            id controller = [NSClassFromString(@"AVSystemController") performSelector:NSSelectorFromString(@"sharedAVSystemController")];
            float want = (float)atof(argv[2]), got = -1;
            NSMethodSignature *sig = [controller methodSignatureForSelector:NSSelectorFromString(@"setVolumeTo:forCategory:")];
            NSInvocation *inv = [NSInvocation invocationWithMethodSignature:sig];
            NSString *category = @"Audio/Video";
            inv.target = controller; inv.selector = NSSelectorFromString(@"setVolumeTo:forCategory:");
            [inv setArgument:&want atIndex:2]; [inv setArgument:&category atIndex:3]; [inv invoke];
            BOOL ok = NO; [inv getReturnValue:&ok];
            sig = [controller methodSignatureForSelector:NSSelectorFromString(@"getVolume:forCategory:")];
            inv = [NSInvocation invocationWithMethodSignature:sig];
            float *out = &got;
            inv.target = controller; inv.selector = NSSelectorFromString(@"getVolume:forCategory:");
            [inv setArgument:&out atIndex:2]; [inv setArgument:&category atIndex:3]; [inv invoke];
            note("tb375fc-audio-test: system volume set=%.3f ok=%d readback=%.3f session=%.3f", want, ok, got, session.outputVolume);
            return 0;
        }
        if (!strcmp(argv[1], "sound")) {
            /* System sound server path (keyboard click / lock sounds). */
            SystemSoundID sound = argc > 2 ? (SystemSoundID)atoi(argv[2]) : 1104;
            AudioServicesPlaySystemSound(sound);
            sleep(2);
            note("tb375fc-audio-test: system sound %u played", (unsigned)sound);
            return 0;
        }
        if (!strcmp(argv[1], "mic-raw")) {
            unsigned sec = argc > 2 ? (unsigned)atoi(argv[2]) : 2;
            if (sec < 1 || sec > 10) sec = 2;
            int fd = open("/dev/hakios-mic", O_RDONLY | O_NONBLOCK);
            if (fd < 0) { note("tb375fc-audio-test: mic-raw open failed: %s", strerror(errno)); return 1; }
            int16_t buf[1024];
            uint64_t total = 0, nz = 0;
            double sum = 0, sum_sq = 0;
            int peak = 0;
            for (unsigned t = 0; t < sec * 100; t++) {
                ssize_t got = read(fd, buf, sizeof(buf));
                if (got > 0) {
                    unsigned n = (unsigned)got / 2;
                    for (unsigned i = 0; i < n; i++) {
                        int v = buf[i], mag = v < 0 ? -v : v;
                        if (mag) nz++;
                        if (mag > peak) peak = mag;
                        sum += v;
                        sum_sq += (double)v * (double)v;
                    }
                    total += n;
                }
                usleep(10000);
            }
            close(fd);
            double mean = total ? sum / (double)total : 0.0;
            double rms = total ? sqrt(sum_sq / (double)total) : 0.0;
            note("tb375fc-audio-test: mic-raw sec=%u frames=%llu nz=%llu mean=%.1f rms=%.1f peak=%d",
                sec, (unsigned long long)total, (unsigned long long)nz, mean, rms, peak);
            return total ? 0 : 1;
        }
        if (!strcmp(argv[1], "record") || !strcmp(argv[1], "record-only") || !strcmp(argv[1], "loopback")) {
            unsigned sec = argc > 2 ? (unsigned)atoi(argv[2]) : 2;
            if (sec < 1 || sec > 10) sec = 2;
            BOOL rec_only = !strcmp(argv[1], "record-only");
            BOOL do_loop = !strcmp(argv[1], "loopback");
            NSString *cat = rec_only ? AVAudioSessionCategoryRecord : AVAudioSessionCategoryPlayAndRecord;
            NSError *rerr = nil;
            BOOL ok = [session setCategory:cat error:&rerr];
            note("tb375fc-audio-test: %s category=%d error=%s inputs=%s", argv[1], ok,
                rerr ? [[rerr description] UTF8String] : "none",
                [[[session availableInputs] description] UTF8String]);
            rerr = nil;
            ok = [session setActive:YES error:&rerr];
            note("tb375fc-audio-test: %s active=%d error=%s", argv[1], ok,
                rerr ? [[rerr description] UTF8String] : "none");
            if (!rec_only) {
                rerr = nil;
                [session overrideOutputAudioPort:AVAudioSessionPortOverrideSpeaker error:&rerr];
            }
            AudioStreamBasicDescription infmt = {.mSampleRate=48000, .mFormatID=kAudioFormatLinearPCM,
                .mFormatFlags=kAudioFormatFlagIsSignedInteger|kAudioFormatFlagIsPacked, .mBytesPerPacket=2,
                .mFramesPerPacket=1, .mBytesPerFrame=2, .mChannelsPerFrame=1, .mBitsPerChannel=16};
            AudioQueueRef iq = NULL;
            rec_callbacks = rec_frames = rec_nonzero = 0;
            rec_cbs_pre_stop = rec_cbs_post_stop = rec_enq_errs = 0;
            rec_stopping = 0;
            memset(rec_bufs, 0, sizeof(rec_bufs));
            rec_sum_sq = rec_sum = 0; rec_peak = 0; rec_phase = 0;
            memset(rec_n, 0, sizeof(rec_n)); memset(rec_sq, 0, sizeof(rec_sq));
            memset(rec_goertzel_re, 0, sizeof(rec_goertzel_re)); memset(rec_goertzel_im, 0, sizeof(rec_goertzel_im));
            memset(rec_pk, 0, sizeof(rec_pk));
            AVAudioSessionRecordPermission perm = [session recordPermission];
            note("tb375fc-audio-test: recordPermission=0x%lx(%c%c%c%c) inputAvail=%d",
                (unsigned long)perm, (int)((perm >> 24) & 0xff), (int)((perm >> 16) & 0xff),
                (int)((perm >> 8) & 0xff), (int)(perm & 0xff), (int)[session isInputAvailable]);
            OSStatus st = AudioQueueNewInput(&infmt, rec_callback, NULL, NULL, NULL, 0, &iq);
            note("tb375fc-audio-test: AudioQueueNewInput=%d", (int)st);
            if (st) { [session setActive:NO error:NULL]; return 1; }
            for (unsigned i = 0; i < 4; i++) {
                AudioQueueBufferRef b;
                st = AudioQueueAllocateBuffer(iq, 4800 * 2, &b);
                if (st) { AudioQueueDispose(iq, true); [session setActive:NO error:NULL]; return 1; }
                rec_bufs[i] = b;
                OSStatus eq = AudioQueueEnqueueBuffer(iq, b, 0, NULL);
                if (eq) {
                    rec_enq_errs++;
                    note("tb375fc-audio-test: pre-enqueue[%u]=%d", i, (int)eq);
                }
            }
            rec_start_ms = mono_ms();
            st = AudioQueueStart(iq, NULL);
            UInt32 running_start = 0, rsz = sizeof(running_start);
            AudioQueueGetProperty(iq, kAudioQueueProperty_IsRunning, &running_start, &rsz);
            note("tb375fc-audio-test: AudioQueueInputStart=%d isRunning=%u route=%s", (int)st,
                (unsigned)running_start, [[[session currentRoute] description] UTF8String]);
            AudioQueueRef oq = NULL;
            if (!st && do_loop) {
                /* 1s ambient baseline, then sec s gentle 1000 Hz tone on speaker while recording */
                usleep(1200000);
                tone_chan_mask = 3;
                tone_freq_l = 1000.0; tone_freq_r = 1000.0;
                amplitude = argc > 3 ? atof(argv[3]) : 3500.0;
                beep = 0; tone_active = 1;
                AudioStreamBasicDescription outfmt = {.mSampleRate=48000, .mFormatID=kAudioFormatLinearPCM,
                    .mFormatFlags=kAudioFormatFlagIsSignedInteger|kAudioFormatFlagIsPacked, .mBytesPerPacket=4,
                    .mFramesPerPacket=1, .mBytesPerFrame=4, .mChannelsPerFrame=2, .mBitsPerChannel=16};
                OSStatus ost = AudioQueueNewOutput(&outfmt, callback, NULL, NULL, NULL, 0, &oq);
                if (!ost) {
                    for (unsigned i = 0; i < 3; i++) {
                        AudioQueueBufferRef b;
                        if (!AudioQueueAllocateBuffer(oq, 4800 * 4, &b)) callback(NULL, oq, b);
                    }
                    AudioQueueSetParameter(oq, kAudioQueueParam_Volume, 0.5f);
                    ost = AudioQueueStart(oq, NULL);
                    usleep(250000); /* let speaker start */
                    rec_phase = 1;
                    sleep(sec);
                    rec_phase = 0;
                    AudioQueueStop(oq, true);
                    AudioQueueDispose(oq, true);
                }
                note("tb375fc-audio-test: loopback out_st=%d", (int)ost);
            } else if (!st) {
                sleep(sec);
            }
            UInt32 running_end = 0;
            AudioQueueGetProperty(iq, kAudioQueueProperty_IsRunning, &running_end, &rsz);
            note("tb375fc-audio-test: pre-stop t=%llums isRunning=%u cbs_pre=%llu frames=%llu enq_errs=%llu",
                (unsigned long long)(mono_ms() - rec_start_ms), (unsigned)running_end,
                (unsigned long long)rec_cbs_pre_stop, (unsigned long long)rec_frames,
                (unsigned long long)rec_enq_errs);
            rec_stopping = 1;
            AudioQueueStop(iq, true);
            AudioQueueDispose(iq, true);
            [session setActive:NO error:NULL];
            double rms = rec_frames ? sqrt(rec_sum_sq / (double)rec_frames) : 0.0;
            note("tb375fc-audio-test: %s cbs=%llu(pre=%llu post=%llu) frames=%llu nz=%llu rms=%.1f peak=%d enq_errs=%llu",
                argv[1], (unsigned long long)rec_callbacks, (unsigned long long)rec_cbs_pre_stop,
                (unsigned long long)rec_cbs_post_stop, (unsigned long long)rec_frames,
                (unsigned long long)rec_nonzero, rms, rec_peak, (unsigned long long)rec_enq_errs);
            if (do_loop) {
                double rms0 = rec_n[0] ? sqrt(rec_sq[0] / (double)rec_n[0]) : 0.0;
                double rms1 = rec_n[1] ? sqrt(rec_sq[1] / (double)rec_n[1]) : 0.0;
                double mag0 = rec_n[0] ? (2.0 * hypot(rec_goertzel_re[0], rec_goertzel_im[0]) / (double)rec_n[0]) : 0.0;
                double mag1 = rec_n[1] ? (2.0 * hypot(rec_goertzel_re[1], rec_goertzel_im[1]) / (double)rec_n[1]) : 0.0;
                note("tb375fc-audio-test: loopback quiet(n=%llu rms=%.1f pk=%d 1k=%.1f) tone(n=%llu rms=%.1f pk=%d 1k=%.1f)",
                    (unsigned long long)rec_n[0], rms0, rec_pk[0], mag0,
                    (unsigned long long)rec_n[1], rms1, rec_pk[1], mag1);
            }
            return (st == 0 && rec_frames > 0) ? 0 : 1;
        }
        if (!strcmp(argv[1], "status")) {
            note("tb375fc-audio-test: volume=%.3f rate=%.1f route=%s inputs=%s", session.outputVolume, session.sampleRate,
                [[[session currentRoute] description] UTF8String],
                [[[session availableInputs] description] UTF8String]);
            return 0;
        }
        return 2;
    }
}
