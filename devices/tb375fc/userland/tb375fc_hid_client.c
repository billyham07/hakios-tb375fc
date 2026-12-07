/*
 * TB375FC: /dev/hakios-hid consumer inside backboardd (linked into libhakios.dylib).
 * Turns IOHIDUserDevice instances created by bluetoothd (Bluetooth keyboards, mice,
 * and game controllers via IOHIDResource) into virtual IOHIDServiceClient services
 * and dispatches keyboard/consumer/button events to iOS's HID event system.
 *
 * Reference: work/references/hakios-xnu-mtk-new (commit 06ac0061, userland/userland/src/inject.c
 * hid_add/hid_report/hid_remove/hid_thread + commit e069a56c hid_parse.h).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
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

#include "tb375fc_hid_parse.h"

#define HAKIOS_HID_DEVICE       "/dev/hakios-hid"
#define HAKIOS_HID_ADD          1u
#define HAKIOS_HID_REPORT       2u
#define HAKIOS_HID_REMOVE       3u

struct hakios_hid_record {
    uint32_t type;
    uint32_t device;
    uint32_t length;
    uint32_t reserved;
    uint64_t time;
};

typedef struct __IOHIDEvent *TBHIDEventRef;
typedef struct __IOHIDEventSystemClient *TBHIDClientRef;
typedef struct __IOHIDServiceClient *TBHIDServiceRef;

struct tb_hid_vsvc_callbacks {
    uint64_t version;
    void (*notification)(void *target, void *refcon, TBHIDServiceRef service, uint32_t type, CFDictionaryRef property);
    Boolean (*setProperty)(void *target, void *refcon, TBHIDServiceRef service, CFStringRef key, CFTypeRef value);
    CFTypeRef (*copyProperty)(void *target, void *refcon, TBHIDServiceRef service, CFStringRef key);
    TBHIDEventRef (*copyEvent)(void *target, void *refcon, TBHIDServiceRef service, uint32_t type, TBHIDEventRef matching, uint32_t options);
    int (*setOutputEvent)(void *target, void *refcon, TBHIDServiceRef service, TBHIDEventRef event);
    CFTypeRef (*copyMatchingEvent)(void *target, void *refcon, TBHIDServiceRef service, CFDictionaryRef matching);
};

extern TBHIDServiceRef IOHIDVirtualServiceClientCreateWithCallbacks(TBHIDClientRef client, CFDictionaryRef attributes,
    const struct tb_hid_vsvc_callbacks *callbacks, void *target, void *refcon);
extern Boolean IOHIDVirtualServiceClientRemove(TBHIDServiceRef service);
extern Boolean IOHIDVirtualServiceClientDispatchEvent(TBHIDServiceRef service, TBHIDEventRef event);
extern TBHIDEventRef IOHIDEventCreateKeyboardEvent(CFAllocatorRef allocator, uint64_t time, uint32_t usagePage,
    uint32_t usage, Boolean down, uint32_t options);
extern CFTypeRef IOCFUnserialize(const char *buffer, CFAllocatorRef allocator, CFOptionFlags options, CFStringRef *error);

#define TB_HID_KEYS_HELD        32
#define TB_HID_DEVICES          8

struct tb_hid_device {
    uint32_t id;
    TBHIDServiceRef service;
    CFMutableDictionaryRef props;
    struct hid_device_layout layout;
    uint32_t held[256][TB_HID_KEYS_HELD];
    uint8_t nheld[256];
    unsigned reports;
    char product[64];
};

static struct tb_hid_device *tb_hid_devices[TB_HID_DEVICES];

static void
tb_hid_say(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        if ((size_t)n >= sizeof(buf)) n = (int)sizeof(buf) - 1;
        write(2, buf, (size_t)n);
        (void)sysctlbyname("kern.tbhid_ulog", NULL, NULL, buf, (size_t)n);
    }
}

static void
tb_hid_cb_notify(void *target, void *refcon, TBHIDServiceRef service, uint32_t type, CFDictionaryRef property)
{
    (void)target; (void)refcon; (void)service; (void)type; (void)property;
}

static Boolean
tb_hid_cb_set_prop(void *target, void *refcon, TBHIDServiceRef service, CFStringRef key, CFTypeRef value)
{
    (void)target; (void)refcon; (void)service; (void)key; (void)value;
    return true;
}

static CFTypeRef
tb_hid_cb_copy_prop(void *target, void *refcon, TBHIDServiceRef service, CFStringRef key)
{
    (void)target; (void)service;
    struct tb_hid_device *d = (struct tb_hid_device *)refcon;
    if (!d || !d->props || !key) return NULL;
    CFTypeRef v = CFDictionaryGetValue(d->props, key);
    return v ? CFRetain(v) : NULL;
}

static TBHIDEventRef
tb_hid_cb_copy_event(void *target, void *refcon, TBHIDServiceRef service, uint32_t type, TBHIDEventRef matching, uint32_t options)
{
    (void)target; (void)refcon; (void)service; (void)type; (void)matching; (void)options;
    return NULL;
}

static int
tb_hid_cb_set_output(void *target, void *refcon, TBHIDServiceRef service, TBHIDEventRef event)
{
    (void)target; (void)refcon; (void)service; (void)event;
    return 0;
}

static CFTypeRef
tb_hid_cb_copy_matching(void *target, void *refcon, TBHIDServiceRef service, CFDictionaryRef matching)
{
    (void)target; (void)refcon; (void)service; (void)matching;
    return NULL;
}

static const struct tb_hid_vsvc_callbacks tb_hid_callbacks = {
    .version = 2,
    .notification = tb_hid_cb_notify,
    .setProperty = tb_hid_cb_set_prop,
    .copyProperty = tb_hid_cb_copy_prop,
    .copyEvent = tb_hid_cb_copy_event,
    .setOutputEvent = tb_hid_cb_set_output,
    .copyMatchingEvent = tb_hid_cb_copy_matching,
};

static int
tb_hid_number(CFDictionaryRef properties, CFStringRef key)
{
    CFNumberRef n = (CFNumberRef)CFDictionaryGetValue(properties, key);
    int value = 0;
    if (n != NULL && CFGetTypeID(n) == CFNumberGetTypeID()) {
        CFNumberGetValue(n, kCFNumberIntType, &value);
    }
    return value;
}

static void
tb_hid_set_int(CFMutableDictionaryRef dict, CFStringRef key, int val)
{
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &val);
    if (n) {
        CFDictionarySetValue(dict, key, n);
        CFRelease(n);
    }
}

static struct tb_hid_device *
tb_hid_find(uint32_t id, unsigned *slot)
{
    for (unsigned i = 0; i < TB_HID_DEVICES; i++) {
        if (tb_hid_devices[i] != NULL && tb_hid_devices[i]->id == id) {
            if (slot != NULL) *slot = i;
            return tb_hid_devices[i];
        }
    }
    return NULL;
}

static void
tb_hid_add(TBHIDClientRef client, uint32_t id, const char *xml)
{
    CFStringRef error = NULL;
    CFTypeRef parsed = IOCFUnserialize(xml, NULL, 0, &error);
    CFDictionaryRef properties = (parsed != NULL && CFGetTypeID(parsed) == CFDictionaryGetTypeID())
        ? (CFDictionaryRef)parsed : NULL;
    if (error != NULL) CFRelease(error);
    if (properties == NULL) {
        tb_hid_say("device %u: properties XML parse failed\n", id);
        if (parsed != NULL) CFRelease(parsed);
        return;
    }

    unsigned slot = 0;
    while (slot < TB_HID_DEVICES && tb_hid_devices[slot] != NULL) slot++;
    struct tb_hid_device *d = (slot < TB_HID_DEVICES) ? (struct tb_hid_device *)calloc(1, sizeof(*d)) : NULL;
    if (d == NULL) {
        CFRelease(parsed);
        return;
    }
    d->id = id;

    CFStringRef name = (CFStringRef)CFDictionaryGetValue(properties, CFSTR("Product"));
    if (name == NULL || CFGetTypeID(name) != CFStringGetTypeID() ||
        !CFStringGetCString(name, d->product, sizeof(d->product), kCFStringEncodingUTF8)) {
        strlcpy(d->product, "HID device", sizeof(d->product));
    }

    CFDataRef descriptor = (CFDataRef)CFDictionaryGetValue(properties, CFSTR("ReportDescriptor"));
    if (descriptor == NULL || CFGetTypeID(descriptor) != CFDataGetTypeID() ||
        !hid_parse(CFDataGetBytePtr(descriptor), (unsigned)CFDataGetLength(descriptor), &d->layout)) {
        tb_hid_say("device %u \"%s\": report descriptor parse incomplete (%ldB)\n", id, d->product,
            descriptor != NULL && CFGetTypeID(descriptor) == CFDataGetTypeID() ? (long)CFDataGetLength(descriptor) : -1L);
    }

    int page = 1, usage = 6;
    for (unsigned i = 0; i < d->layout.napplications; i++) {
        if (i == 0 || (d->layout.application[i].page == 1 && d->layout.application[i].usage == 6)) {
            page = d->layout.application[i].page;
            usage = d->layout.application[i].usage;
        }
        if (page == 1 && usage == 6) break;
    }

    tb_hid_say("device %u \"%s\" (vid=%#x pid=%#x): %u fields, %u apps, svc {%#x,%#x}\n",
        id, d->product, tb_hid_number(properties, CFSTR("VendorID")),
        tb_hid_number(properties, CFSTR("ProductID")),
        d->layout.nfields, d->layout.napplications, page, usage);

    d->props = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFStringRef cf_prod = CFStringCreateWithCString(NULL, d->product, kCFStringEncodingUTF8);
    if (cf_prod) {
        CFDictionarySetValue(d->props, CFSTR("Product"), cf_prod);
        CFRelease(cf_prod);
    }
    tb_hid_set_int(d->props, CFSTR("PrimaryUsagePage"), page);
    tb_hid_set_int(d->props, CFSTR("PrimaryUsage"), usage);
    CFMutableDictionaryRef pair = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    tb_hid_set_int(pair, CFSTR("DeviceUsagePage"), page);
    tb_hid_set_int(pair, CFSTR("DeviceUsage"), usage);
    CFArrayRef pairs = CFArrayCreate(NULL, (const void **)&pair, 1, &kCFTypeArrayCallBacks);
    CFDictionarySetValue(d->props, CFSTR("DeviceUsagePairs"), pairs);
    CFRelease(pairs);
    CFRelease(pair);

    CFDictionarySetValue(d->props, CFSTR("Built-In"), kCFBooleanFalse);
    CFTypeRef transport = CFDictionaryGetValue(properties, CFSTR("Transport"));
    CFDictionarySetValue(d->props, CFSTR("Transport"), transport != NULL ? transport : CFSTR("Bluetooth"));
    static const CFStringRef copy_keys[4] = { CFSTR("VendorID"), CFSTR("ProductID"), CFSTR("CountryCode"), CFSTR("Manufacturer") };
    for (unsigned i = 0; i < 4; i++) {
        CFTypeRef val = CFDictionaryGetValue(properties, copy_keys[i]);
        if (val != NULL) CFDictionarySetValue(d->props, copy_keys[i], val);
    }
    if (!CFDictionaryGetValue(d->props, CFSTR("Manufacturer"))) {
        CFDictionarySetValue(d->props, CFSTR("Manufacturer"), CFSTR(""));
    }

    d->service = IOHIDVirtualServiceClientCreateWithCallbacks(client, d->props, &tb_hid_callbacks, NULL, d);
    CFRelease(parsed);
    if (d->service == NULL) {
        tb_hid_say("device %u \"%s\": event server rejected virtual service\n", id, d->product);
    } else {
        tb_hid_say("device %u \"%s\": virtual HID service %p ready\n", id, d->product, (void *)d->service);
    }
    tb_hid_devices[slot] = d;
}

static void
tb_hid_key(struct tb_hid_device *d, uint64_t time, uint32_t usage, bool down)
{
    if (d->reports <= 40) {
        tb_hid_say("device %u: key %#x/%#x %s\n", d->id, usage >> 16, usage & 0xffff, down ? "down" : "up");
    }
    if (d->service == NULL) return;
    TBHIDEventRef event = IOHIDEventCreateKeyboardEvent(NULL, time, usage >> 16, usage & 0xffff, down, 0);
    if (event != NULL) {
        IOHIDVirtualServiceClientDispatchEvent(d->service, event);
        CFRelease(event);
    }
}

static void
tb_hid_report(struct tb_hid_device *d, uint64_t time, const uint8_t *report, unsigned length)
{
    uint32_t keys[TB_HID_KEYS_HELD];
    int n = hid_keys(&d->layout, report, length, keys, TB_HID_KEYS_HELD);
    uint8_t id = (d->layout.has_ids && length != 0) ? report[0] : 0;
    uint32_t *held = d->held[id];

    if (d->reports++ < 12) {
        char hex[3 * 16 + 1] = "";
        for (unsigned i = 0; i < length && i < 16; i++) {
            snprintf(hex + 3 * i, sizeof(hex) - 3 * i, "%02x ", report[i]);
        }
        tb_hid_say("device %u: report %uB: %s(%d keys)\n", d->id, length, hex, n);
    }
    if (n < 0) return;

    for (unsigned i = 0; i < d->nheld[id]; i++) {
        bool still = false;
        for (int k = 0; k < n && !still; k++) {
            if (keys[k] == held[i]) still = true;
        }
        if (!still) tb_hid_key(d, time, held[i], false);
    }
    for (int k = 0; k < n; k++) {
        bool was = false;
        for (unsigned i = 0; i < d->nheld[id] && !was; i++) {
            if (keys[k] == held[i]) was = true;
        }
        if (!was) tb_hid_key(d, time, keys[k], true);
    }
    memcpy(held, keys, (size_t)n * sizeof(keys[0]));
    d->nheld[id] = (uint8_t)n;
}

static void
tb_hid_remove(uint32_t id)
{
    unsigned slot = 0;
    struct tb_hid_device *d = tb_hid_find(id, &slot);
    if (d == NULL) return;
    for (unsigned r = 0; r < 256; r++) {
        for (unsigned i = 0; i < d->nheld[r]; i++) {
            tb_hid_key(d, mach_absolute_time(), d->held[r][i], false);
        }
    }
    tb_hid_say("device %u \"%s\" removed after %u reports\n", id, d->product, d->reports);
    if (d->service != NULL) {
        IOHIDVirtualServiceClientRemove(d->service);
        CFRelease(d->service);
    }
    if (d->props != NULL) CFRelease(d->props);
    tb_hid_devices[slot] = NULL;
    free(d);
}

static void *
tb_hid_thread(void *arg)
{
    TBHIDClientRef client = (TBHIDClientRef)arg;
    static uint8_t buffer[96 * 1024];
    int fd;
    ssize_t n;

    pthread_setname_np("tb375fc hid");
    fd = open(HAKIOS_HID_DEVICE, O_RDONLY);
    if (fd < 0) {
        tb_hid_say("open %s failed: %s\n", HAKIOS_HID_DEVICE, strerror(errno));
        return NULL;
    }
    tb_hid_say("listening on %s\n", HAKIOS_HID_DEVICE);
    while ((n = read(fd, buffer, sizeof(buffer))) > 0) {
        for (size_t at = 0; at + sizeof(struct hakios_hid_record) <= (size_t)n;) {
            const struct hakios_hid_record *r = (const struct hakios_hid_record *)(buffer + at);
            const uint8_t *bytes = buffer + at + sizeof(*r);
            if (at + sizeof(*r) + r->length > (size_t)n) break;
            switch (r->type) {
            case HAKIOS_HID_ADD:
                if (r->length != 0 && bytes[r->length - 1] == 0) {
                    tb_hid_add(client, r->device, (const char *)bytes);
                }
                break;
            case HAKIOS_HID_REPORT: {
                struct tb_hid_device *d = tb_hid_find(r->device, NULL);
                if (d != NULL) tb_hid_report(d, r->time, bytes, r->length);
                break;
            }
            case HAKIOS_HID_REMOVE:
                tb_hid_remove(r->device);
                break;
            default:
                break;
            }
            at += sizeof(*r) + ((r->length + 7u) & ~7u);
        }
    }
    tb_hid_say("%s closed (%s)\n", HAKIOS_HID_DEVICE, n < 0 ? strerror(errno) : "eof");
    close(fd);
    return NULL;
}

void
tb375fc_hid_start(void *client)
{
    pthread_t th;
    if (pthread_create(&th, NULL, tb_hid_thread, client) == 0) {
        pthread_detach(th);
    }
}
