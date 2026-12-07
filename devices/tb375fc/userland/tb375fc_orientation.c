/*
 * TB375FC: virtual HID accelerometer ({0xff00, 0x03}) and device orientation ({0x20, 0x8a})
 * services inside backboardd (linked into libhakios.dylib alongside inject.c).
 *
 * References:
 *   - work/references/hakios-xnu-mtk-new (origin/common:userland/userland/src/hid_orientation.h,
 *     commit 06ac0061: register accelerometer before orientation so CLOrientationNotifier sees both).
 *   - work/references/ipocos/ios18/tools/motion18-activate.m (copyEvent/copyMatchingEvent,
 *     IOHIDEventCreateDeviceOrientationEventWithUsage + 0xff15/2 timestamp child).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

typedef struct __IOHIDEvent *TBHIDEventRef;
typedef struct __IOHIDEventSystemClient *TBHIDClientRef;
typedef struct __IOHIDServiceClient *TBHIDServiceRef;

struct tb_vsvc_callbacks {
    uint64_t version;
    void (*notification)(void *target, void *refcon, TBHIDServiceRef service, uint32_t type, CFDictionaryRef property);
    Boolean (*setProperty)(void *target, void *refcon, TBHIDServiceRef service, CFStringRef key, CFTypeRef value);
    CFTypeRef (*copyProperty)(void *target, void *refcon, TBHIDServiceRef service, CFStringRef key);
    TBHIDEventRef (*copyEvent)(void *target, void *refcon, TBHIDServiceRef service, uint32_t type, TBHIDEventRef matching, uint32_t options);
    int (*setOutputEvent)(void *target, void *refcon, TBHIDServiceRef service, TBHIDEventRef event);
    CFTypeRef (*copyMatchingEvent)(void *target, void *refcon, TBHIDServiceRef service, CFDictionaryRef matching);
};

extern TBHIDServiceRef IOHIDVirtualServiceClientCreateWithCallbacks(TBHIDClientRef client, CFDictionaryRef attributes,
    const struct tb_vsvc_callbacks *callbacks, void *target, void *refcon);
extern Boolean IOHIDVirtualServiceClientRemove(TBHIDServiceRef service);
extern Boolean IOHIDVirtualServiceClientDispatchEvent(TBHIDServiceRef service, TBHIDEventRef event);
extern void IOHIDEventAppendEvent(TBHIDEventRef parent, TBHIDEventRef child, uint32_t options);
extern void IOHIDEventSetIntegerValue(TBHIDEventRef event, uint32_t field, CFIndex value);

typedef TBHIDEventRef (*tb_event_create_fn)(CFAllocatorRef, uint32_t, uint64_t, uint32_t);
typedef TBHIDEventRef (*tb_orient_usage_fn)(CFAllocatorRef, uint64_t, uint32_t, uint32_t);
typedef TBHIDEventRef (*tb_vendor_create_fn)(CFAllocatorRef, uint64_t, uint32_t, uint32_t, uint32_t, const uint8_t *, CFIndex, uint32_t);
typedef TBHIDEventRef (*tb_accel_create_fn)(CFAllocatorRef, uint64_t, double, double, double, uint32_t);
typedef TBHIDEventRef (*tb_gyro_create_fn)(CFAllocatorRef, uint64_t, double, double, double, uint32_t);
typedef TBHIDEventRef (*tb_als_create_fn)(CFAllocatorRef, uint64_t, uint32_t, uint32_t);
typedef void (*tb_event_set_float_fn)(TBHIDEventRef, uint32_t, double);

#define TB_HID_PAGE_SENSOR           0x20
#define TB_HID_USAGE_ORIENTATION     0x8a
#define TB_HID_PAGE_APPLE_MOTION     0xff00
#define TB_HID_USAGE_ACCELEROMETER   0x03
#define TB_HID_USAGE_ALS             0x04
#define TB_HID_USAGE_GYROSCOPE       0x09

#define TB_HID_EVENT_ORIENTATION     10
#define TB_HID_EVENT_ALS             12
#define TB_HID_EVENT_ACCELEROMETER   13
#define TB_HID_EVENT_GYRO            20
#define TB_FIELD_IS_BUILT_IN         0x4
#define TB_FIELD_ORIENT_KIND         0xa0003
#define TB_ORIENT_KIND_USAGE         1
#define TB_FIELD_ORIENT_USAGE        0xa0004
#define TB_ORIENT_USAGE_BASE         0x64
#define TB_HID_PAGE_SENSOR_TIME      0xff15
#define TB_HID_USAGE_SENSOR_TIME     2

#define TB_ORIENT_LOOK_MS            50
#define TB_ORIENT_AGAIN_MS           10000
#define TB_ORIENT_WAIT_S             60

struct tb_motion_svc {
    const char *tag;
    uint32_t event_type;
    CFMutableDictionaryRef props;
    CFMutableSetRef logged;
    TBHIDServiceRef service;
    TBHIDEventRef last;
    pthread_mutex_t lock;
    volatile bool opened;
    volatile int report_interval_us;
    volatile int batch_interval_us;
    volatile uint32_t asked;
    uint32_t dispatched;
    uint32_t rejected;
};

static tb_event_create_fn fn_event_create;
static tb_orient_usage_fn fn_orient_usage;
static tb_vendor_create_fn fn_vendor_create;
static tb_accel_create_fn fn_accel_create;
static tb_gyro_create_fn fn_gyro_create;
static tb_als_create_fn fn_als_create;
static tb_event_set_float_fn fn_event_set_float;

static void
tb_ori_say(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        if ((size_t)n >= sizeof(buf)) n = (int)sizeof(buf) - 1;
        write(2, buf, (size_t)n);
        (void)sysctlbyname("kern.tbscp_ulog", NULL, NULL, buf, (size_t)n);
    }
}

static int
tb_sysctl_int(const char *name)
{
    int v = 0;
    size_t sz = sizeof(v);
    if (sysctlbyname(name, &v, &sz, NULL, 0) != 0 || sz != sizeof(v)) return -1;
    return v;
}

static bool
tb_sysctl_accel(int32_t out[4])
{
    size_t sz = 4 * sizeof(int32_t);
    return sysctlbyname("kern.tbscp_accel", out, &sz, NULL, 0) == 0 && sz == 4 * sizeof(int32_t);
}

static bool
tb_sysctl_gyro(int32_t out[4])
{
    size_t sz = 4 * sizeof(int32_t);
    return sysctlbyname("kern.tbscp_gyro", out, &sz, NULL, 0) == 0 && sz == 4 * sizeof(int32_t);
}

static bool
tb_sysctl_light(uint32_t out[2])
{
    size_t sz = 2 * sizeof(uint32_t);
    return sysctlbyname("kern.tbscp_light", out, &sz, NULL, 0) == 0 && sz == 2 * sizeof(uint32_t);
}

static uint64_t
tb_now_ms(void)
{
    static mach_timebase_info_data_t tb;
    if (tb.denom == 0) mach_timebase_info(&tb);
    return mach_absolute_time() * tb.numer / tb.denom / 1000000ULL;
}

static CFNumberRef
tb_cfnum(int v)
{
    return CFNumberCreate(NULL, kCFNumberIntType, &v);
}

static CFTypeRef
tb_svc_copy_prop(__unused void *target, void *refcon, __unused TBHIDServiceRef service, CFStringRef key)
{
    struct tb_motion_svc *s = (struct tb_motion_svc *)refcon;
    if (!key) return NULL;
    pthread_mutex_lock(&s->lock);
    CFTypeRef v = CFDictionaryGetValue(s->props, key);
    if (v) CFRetain(v);
    pthread_mutex_unlock(&s->lock);
    return v;
}

static Boolean
tb_svc_set_prop(__unused void *target, void *refcon, __unused TBHIDServiceRef service, CFStringRef key, CFTypeRef value)
{
    struct tb_motion_svc *s = (struct tb_motion_svc *)refcon;
    if (!key || !value) return false;
    pthread_mutex_lock(&s->lock);
    CFDictionarySetValue(s->props, key, value);
    if (CFEqual(key, CFSTR("DeviceOpenedByEventSystem")) && CFGetTypeID(value) == CFBooleanGetTypeID()) {
        s->opened = CFBooleanGetValue(value);
        if (s->opened) s->asked++;
    } else if (CFEqual(key, CFSTR("ReportInterval")) && CFGetTypeID(value) == CFNumberGetTypeID()) {
        int iv = 0;
        CFNumberGetValue(value, kCFNumberIntType, &iv);
        s->report_interval_us = iv;
        s->asked++;
    } else if (CFEqual(key, CFSTR("BatchInterval")) && CFGetTypeID(value) == CFNumberGetTypeID()) {
        int iv = 0;
        CFNumberGetValue(value, kCFNumberIntType, &iv);
        s->batch_interval_us = iv;
        s->asked++;
    }
    if (CFSetGetCount(s->logged) < 20 && !CFSetContainsValue(s->logged, key)) {
        char kname[96] = "?", vtxt[128] = "?";
        CFSetAddValue(s->logged, key);
        CFStringGetCString(key, kname, sizeof(kname), kCFStringEncodingUTF8);
        CFStringRef desc = CFCopyDescription(value);
        if (desc) {
            CFStringGetCString(desc, vtxt, sizeof(vtxt), kCFStringEncodingUTF8);
            CFRelease(desc);
        }
        tb_ori_say("tb375fc: %s: setProperty \"%s\" = %s\n", s->tag, kname, vtxt);
    }
    pthread_mutex_unlock(&s->lock);
    return true;
}

static TBHIDEventRef
tb_svc_copy_event(__unused void *target, void *refcon, __unused TBHIDServiceRef service,
    uint32_t type, __unused TBHIDEventRef matching, __unused uint32_t options)
{
    struct tb_motion_svc *s = (struct tb_motion_svc *)refcon;
    pthread_mutex_lock(&s->lock);
    TBHIDEventRef ev = (!type || type == s->event_type) ? s->last : NULL;
    if (ev) CFRetain(ev);
    pthread_mutex_unlock(&s->lock);
    return ev;
}

static CFTypeRef
tb_svc_copy_matching_event(void *target, void *refcon, TBHIDServiceRef service, CFDictionaryRef matching)
{
    uint32_t type = 0;
    CFTypeRef v = matching ? CFDictionaryGetValue(matching, CFSTR("EventType")) : NULL;
    if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
        CFNumberGetValue(v, kCFNumberSInt32Type, &type);
    }
    return tb_svc_copy_event(target, refcon, service, type, NULL, 0);
}

static void
tb_svc_notify(__unused void *target, __unused void *refcon, __unused TBHIDServiceRef service,
    __unused uint32_t type, __unused CFDictionaryRef property)
{
}

static const struct tb_vsvc_callbacks tb_motion_callbacks = {
    .version = 2,
    .notification = tb_svc_notify,
    .setProperty = tb_svc_set_prop,
    .copyProperty = tb_svc_copy_prop,
    .copyEvent = tb_svc_copy_event,
    .copyMatchingEvent = tb_svc_copy_matching_event,
};

static TBHIDServiceRef
tb_make_motion_service(TBHIDClientRef client, struct tb_motion_svc *s, const char *product,
    int page, int usage, uint32_t event_type, int report_interval_us)
{
    pthread_mutex_init(&s->lock, NULL);
    s->event_type = event_type;
    s->logged = CFSetCreateMutable(NULL, 0, &kCFTypeSetCallBacks);
    CFMutableDictionaryRef props = CFDictionaryCreateMutable(NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFMutableDictionaryRef pair = CFDictionaryCreateMutable(NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFStringRef name = CFStringCreateWithCString(NULL, product, kCFStringEncodingUTF8);
    CFNumberRef pnum = tb_cfnum(page), unum = tb_cfnum(usage), zero = tb_cfnum(0);
    CFNumberRef mask = tb_cfnum((int)(1u << event_type));
    CFNumberRef rint = tb_cfnum(report_interval_us);

    CFDictionarySetValue(pair, CFSTR("DeviceUsagePage"), pnum);
    CFDictionarySetValue(pair, CFSTR("DeviceUsage"), unum);
    CFArrayRef pairs = CFArrayCreate(NULL, (const void **)&pair, 1, &kCFTypeArrayCallBacks);
    CFDictionarySetValue(props, CFSTR("PrimaryUsagePage"), pnum);
    CFDictionarySetValue(props, CFSTR("PrimaryUsage"), unum);
    CFDictionarySetValue(props, CFSTR("DeviceUsagePage"), pnum);
    CFDictionarySetValue(props, CFSTR("DeviceUsage"), unum);
    CFDictionarySetValue(props, CFSTR("DeviceUsagePairs"), pairs);
    CFDictionarySetValue(props, CFSTR("Built-In"), kCFBooleanTrue);
    CFDictionarySetValue(props, CFSTR("Transport"), CFSTR("SCP"));
    CFDictionarySetValue(props, CFSTR("Manufacturer"), CFSTR("MediaTek"));
    CFDictionarySetValue(props, CFSTR("Product"), name);
    CFDictionarySetValue(props, CFSTR("VendorID"), zero);
    CFDictionarySetValue(props, CFSTR("ProductID"), unum);
    CFDictionarySetValue(props, CFSTR("ReportInterval"), rint);
    CFDictionarySetValue(props, CFSTR("EventTypeMask"), mask);
    if (page == TB_HID_PAGE_APPLE_MOTION && usage == TB_HID_USAGE_ALS) {
        CFDictionarySetValue(props, CFSTR("ALSSensorType"), zero);
    }

    CFRelease(pair); CFRelease(pairs); CFRelease(name);
    CFRelease(pnum); CFRelease(unum); CFRelease(zero); CFRelease(mask); CFRelease(rint);

    s->props = props;
    TBHIDServiceRef svc = NULL;
    for (int attempt = 1; attempt <= 10; attempt++) {
        s->opened = false;
        svc = IOHIDVirtualServiceClientCreateWithCallbacks(client, props, &tb_motion_callbacks, NULL, s);
        if (!svc) break;
        for (int t = 0; t < 20 && !s->opened; t++) usleep(100000);
        if (s->opened) break;
        tb_ori_say("tb375fc: %s: not opened on attempt %d, retrying\n", s->tag, attempt);
        IOHIDVirtualServiceClientRemove(svc);
        CFRelease(svc);
        svc = NULL;
    }
    s->service = svc;
    tb_ori_say("tb375fc: %s: service %p (page %#x usage %#x opened=%d)\n",
        s->tag, (void *)svc, page, usage, (int)s->opened);
    return svc;
}

static bool
tb_dispatch(struct tb_motion_svc *s, TBHIDEventRef ev)
{
    if (!s->service || !ev) return false;
    pthread_mutex_lock(&s->lock);
    if (s->last) CFRelease(s->last);
    s->last = (TBHIDEventRef)CFRetain(ev);
    pthread_mutex_unlock(&s->lock);
    bool ok = IOHIDVirtualServiceClientDispatchEvent(s->service, ev);
    if (ok) s->dispatched++;
    else s->rejected++;
    return ok;
}

static bool
tb_send_orientation(struct tb_motion_svc *s, int orient, uint64_t stamp)
{
    uint8_t when[8];
    for (unsigned i = 0; i < 8; i++) when[i] = (uint8_t)(stamp >> (8 * i));

    TBHIDEventRef ev = NULL;
    uint32_t usage = TB_ORIENT_USAGE_BASE + (uint32_t)orient;
    if (fn_orient_usage) {
        ev = fn_orient_usage(NULL, stamp, usage, 0);
    } else if (fn_event_create) {
        ev = fn_event_create(NULL, TB_HID_EVENT_ORIENTATION, stamp, 0);
        if (ev) {
            IOHIDEventSetIntegerValue(ev, TB_FIELD_ORIENT_KIND, TB_ORIENT_KIND_USAGE);
            IOHIDEventSetIntegerValue(ev, TB_FIELD_ORIENT_USAGE, (CFIndex)usage);
        }
    }
    if (!ev) return false;
    IOHIDEventSetIntegerValue(ev, TB_FIELD_IS_BUILT_IN, 1);

    if (fn_vendor_create) {
        TBHIDEventRef child = fn_vendor_create(NULL, stamp, TB_HID_PAGE_SENSOR_TIME,
            TB_HID_USAGE_SENSOR_TIME, 0, when, sizeof(when), 0);
        if (child) {
            IOHIDEventAppendEvent(ev, child, 0);
            CFRelease(child);
        }
    }
    bool ok = tb_dispatch(s, ev);
    CFRelease(ev);
    return ok;
}

static void
tb_send_accel(struct tb_motion_svc *s, int32_t dx_mg, int32_t dy_mg, int32_t dz_mg, uint64_t stamp)
{
    double gx = dx_mg / 1000.0;
    double gy = dy_mg / 1000.0;
    double gz = dz_mg / 1000.0;
    TBHIDEventRef ev = NULL;
    if (fn_accel_create) {
        ev = fn_accel_create(NULL, stamp, gx, gy, gz, 0);
    } else if (fn_event_create && fn_event_set_float) {
        ev = fn_event_create(NULL, TB_HID_EVENT_ACCELEROMETER, stamp, 0);
        if (ev) {
            fn_event_set_float(ev, (TB_HID_EVENT_ACCELEROMETER << 16) + 0, gx);
            fn_event_set_float(ev, (TB_HID_EVENT_ACCELEROMETER << 16) + 1, gy);
            fn_event_set_float(ev, (TB_HID_EVENT_ACCELEROMETER << 16) + 2, gz);
        }
    }
    if (!ev) return;
    IOHIDEventSetIntegerValue(ev, TB_FIELD_IS_BUILT_IN, 1);
    (void)tb_dispatch(s, ev);
    CFRelease(ev);
}

static void
tb_send_gyro(struct tb_motion_svc *s, int32_t gx_mrads, int32_t gy_mrads, int32_t gz_mrads, uint64_t stamp)
{
    double rx = gx_mrads / 1000.0;
    double ry = gy_mrads / 1000.0;
    double rz = gz_mrads / 1000.0;
    TBHIDEventRef ev = NULL;
    if (fn_gyro_create) {
        ev = fn_gyro_create(NULL, stamp, rx, ry, rz, 0);
    } else if (fn_event_create && fn_event_set_float) {
        ev = fn_event_create(NULL, TB_HID_EVENT_GYRO, stamp, 0);
        if (ev) {
            fn_event_set_float(ev, (TB_HID_EVENT_GYRO << 16) + 0, rx);
            fn_event_set_float(ev, (TB_HID_EVENT_GYRO << 16) + 1, ry);
            fn_event_set_float(ev, (TB_HID_EVENT_GYRO << 16) + 2, rz);
        }
    }
    if (!ev) return;
    IOHIDEventSetIntegerValue(ev, TB_FIELD_IS_BUILT_IN, 1);
    (void)tb_dispatch(s, ev);
    CFRelease(ev);
}

static void
tb_send_light(struct tb_motion_svc *s, uint32_t lux, uint64_t stamp)
{
    if (!fn_als_create) return;
    TBHIDEventRef ev = fn_als_create(NULL, stamp, lux, 0);
    if (!ev) return;
    IOHIDEventSetIntegerValue(ev, TB_FIELD_IS_BUILT_IN, 1);
    (void)tb_dispatch(s, ev);
    CFRelease(ev);
}

static void *
tb_orientation_thread(void *arg)
{
    static const char *const names[] = {
        "unknown", "portrait", "portrait-upside-down", "landscape-left",
        "landscape-right", "face-up", "face-down"
    };
    TBHIDClientRef client = (TBHIDClientRef)arg;
    pthread_setname_np("tb375fc orientation");

    int waited = 0;
    while (tb_sysctl_int("hw.sensors.hid") != 1) {
        if (++waited > TB_ORIENT_WAIT_S) {
            tb_ori_say("tb375fc: orientation: hw.sensors.hid stayed != 1 for %ds; exiting\n", TB_ORIENT_WAIT_S);
            return NULL;
        }
        sleep(1);
    }

    fn_event_create = (tb_event_create_fn)dlsym(RTLD_DEFAULT, "IOHIDEventCreate");
    fn_orient_usage = (tb_orient_usage_fn)dlsym(RTLD_DEFAULT, "IOHIDEventCreateDeviceOrientationEventWithUsage");
    fn_vendor_create = (tb_vendor_create_fn)dlsym(RTLD_DEFAULT, "IOHIDEventCreateVendorDefinedEvent");
    fn_accel_create = (tb_accel_create_fn)dlsym(RTLD_DEFAULT, "IOHIDEventCreateAccelerometerEvent");
    fn_gyro_create = (tb_gyro_create_fn)dlsym(RTLD_DEFAULT, "IOHIDEventCreateGyroEvent");
    fn_als_create = (tb_als_create_fn)dlsym(RTLD_DEFAULT, "IOHIDEventCreateAmbientLightSensorEvent");
    fn_event_set_float = (tb_event_set_float_fn)dlsym(RTLD_DEFAULT, "IOHIDEventSetFloatValue");

    tb_ori_say("tb375fc: orientation: syms create=%d usage=%d vendor=%d accel=%d gyro=%d als=%d\n",
        fn_event_create != NULL, fn_orient_usage != NULL, fn_vendor_create != NULL,
        fn_accel_create != NULL, fn_gyro_create != NULL, fn_als_create != NULL);
    if (!fn_orient_usage && !fn_event_create) {
        tb_ori_say("tb375fc: orientation: missing IOHIDEvent creation APIs\n");
        return NULL;
    }

    static struct tb_motion_svc accel_svc = { .tag = "accel" };
    static struct tb_motion_svc gyro_svc = { .tag = "gyro" };
    static struct tb_motion_svc orient_svc = { .tag = "orientation" };
    static struct tb_motion_svc als_svc = { .tag = "als" };

    /* Register accel + gyro BEFORE orientation, and ALS AFTER orientation (HakiOS 06ac0061). */
    tb_make_motion_service(client, &accel_svc, "TB375FC accelerometer",
        TB_HID_PAGE_APPLE_MOTION, TB_HID_USAGE_ACCELEROMETER, TB_HID_EVENT_ACCELEROMETER, 20000);
    tb_make_motion_service(client, &gyro_svc, "TB375FC gyroscope",
        TB_HID_PAGE_APPLE_MOTION, TB_HID_USAGE_GYROSCOPE, TB_HID_EVENT_GYRO, 20000);
    if (!tb_make_motion_service(client, &orient_svc, "TB375FC device orientation",
        TB_HID_PAGE_SENSOR, TB_HID_USAGE_ORIENTATION, TB_HID_EVENT_ORIENTATION, 100000)) {
        return NULL;
    }
    tb_make_motion_service(client, &als_svc, "TB375FC ambient light sensor",
        TB_HID_PAGE_APPLE_MOTION, TB_HID_USAGE_ALS, TB_HID_EVENT_ALS, 200000);

    int last_sent = 0;
    uint64_t last_sent_ms = 0;
    uint64_t last_als_ms = 0;
    uint64_t last_stamp = 0;
    uint32_t last_asked = 0;
    int32_t last_accel_seq = 0;
    int32_t last_gyro_seq = 0;
    uint32_t last_light_seq = 0;
    uint32_t last_lux = 0;

    while (tb_sysctl_int("hw.sensors.hid") == 1) {
        uint64_t now_ms = tb_now_ms();
        uint64_t now_ts = mach_absolute_time();
        if (now_ts <= last_stamp) now_ts = last_stamp + 1;

        /* Feed accelerometer when client requests reports or initial priming */
        int32_t acc[4] = { 0 };
        if (accel_svc.service && tb_sysctl_accel(acc) && acc[3] != last_accel_seq) {
            if (accel_svc.report_interval_us > 0 || accel_svc.batch_interval_us > 0 || accel_svc.dispatched < 5) {
                last_accel_seq = acc[3];
                last_stamp = now_ts;
                tb_send_accel(&accel_svc, acc[0], acc[1], acc[2], now_ts);
            }
        }

        /* Feed gyroscope when client requests reports or initial priming */
        int32_t gyr[4] = { 0 };
        if (gyro_svc.service && tb_sysctl_gyro(gyr) && gyr[3] != last_gyro_seq) {
            if (gyro_svc.report_interval_us > 0 || gyro_svc.batch_interval_us > 0 || gyro_svc.dispatched < 5) {
                last_gyro_seq = gyr[3];
                uint64_t ts = mach_absolute_time();
                if (ts <= last_stamp) ts = last_stamp + 1;
                last_stamp = ts;
                tb_send_gyro(&gyro_svc, gyr[0], gyr[1], gyr[2], ts);
            }
        }

        /* Feed ambient light sensor on new sample or 1 Hz heartbeat when client asks */
        uint32_t lgt[2] = { 0 };
        if (als_svc.service && tb_sysctl_light(lgt) && lgt[1] > 0) {
            bool changed = (lgt[1] != last_light_seq);
            bool heartbeat = (als_svc.report_interval_us > 0 && (now_ms - last_als_ms) >= 1000);
            if (changed || heartbeat) {
                last_light_seq = lgt[1];
                last_lux = lgt[0];
                last_als_ms = now_ms;
                uint64_t ts = mach_absolute_time();
                if (ts <= last_stamp) ts = last_stamp + 1;
                last_stamp = ts;
                tb_send_light(&als_svc, last_lux, ts);
                if (als_svc.dispatched <= 3) {
                    tb_ori_say("tb375fc: als: lux=%u disp=%u rej=%u\n", last_lux, als_svc.dispatched, als_svc.rejected);
                }
            }
        }

        int ori = tb_sysctl_int("hw.sensors.orientation");
        uint32_t asked_now = orient_svc.asked;
        bool due = (ori >= 1 && ori <= 6) &&
            (ori != last_sent || asked_now != last_asked || (now_ms - last_sent_ms) >= TB_ORIENT_AGAIN_MS);
        if (due) {
            uint64_t ts = mach_absolute_time();
            if (ts <= last_stamp) ts = last_stamp + 1;
            last_stamp = ts;
            bool ok = tb_send_orientation(&orient_svc, ori, ts);
            if (ori != last_sent || asked_now != last_asked) {
                tb_ori_say("tb375fc: orientation: -> %s (%d, usage %#x) ok=%d disp=%u rej=%u accel_disp=%u\n",
                    names[ori], ori, TB_ORIENT_USAGE_BASE + (uint32_t)ori,
                    (int)ok, orient_svc.dispatched, orient_svc.rejected, accel_svc.dispatched);
            }
            last_sent = ori;
            last_sent_ms = now_ms;
            last_asked = asked_now;
        }
        usleep(TB_ORIENT_LOOK_MS * 1000);
    }
    tb_ori_say("tb375fc: orientation: hw.sensors.hid dropped; stopping\n");
    return NULL;
}

void
tb375fc_orientation_start(void *client)
{
    if (!client) return;
    if (tb_sysctl_int("hw.sensors.hid") < 0) return;
    pthread_t th;
    if (pthread_create(&th, NULL, tb_orientation_thread, client) == 0) {
        pthread_detach(th);
    }
}
