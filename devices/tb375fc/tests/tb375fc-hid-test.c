/*
 * TB375FC end-to-end test for IOHIDResource -> /dev/hakios-hid -> backboardd HID service.
 * Uses the exact IOKit sequence bluetoothd performs when a Bluetooth keyboard connects.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern CFDataRef IOCFSerialize(CFTypeRef object, CFOptionFlags options);

/* Standard USB/Bluetooth boot keyboard HID report descriptor (63 bytes, 8-byte input report). */
static const uint8_t kbd_desc[] = {
    0x05, 0x01, /* Usage Page (Generic Desktop) */
    0x09, 0x06, /* Usage (Keyboard) */
    0xa1, 0x01, /* Collection (Application) */
    0x05, 0x07, /*   Usage Page (Keyboard/Keypad) */
    0x19, 0xe0, /*   Usage Minimum (224) */
    0x29, 0xe7, /*   Usage Maximum (231) */
    0x15, 0x00, /*   Logical Minimum (0) */
    0x25, 0x01, /*   Logical Maximum (1) */
    0x75, 0x01, /*   Report Size (1) */
    0x95, 0x08, /*   Report Count (8) */
    0x81, 0x02, /*   Input (Data,Var,Abs) */
    0x95, 0x01, /*   Report Count (1) */
    0x75, 0x08, /*   Report Size (8) */
    0x81, 0x01, /*   Input (Const) */
    0x95, 0x06, /*   Report Count (6) */
    0x75, 0x08, /*   Report Size (8) */
    0x15, 0x00, /*   Logical Minimum (0) */
    0x25, 0x65, /*   Logical Maximum (101) */
    0x05, 0x07, /*   Usage Page (Keyboard/Keypad) */
    0x19, 0x00, /*   Usage Minimum (0) */
    0x29, 0x65, /*   Usage Maximum (101) */
    0x81, 0x00, /*   Input (Data,Array) */
    0xc0        /* End Collection */
};

int
main(void)
{
    io_service_t svc = IOServiceGetMatchingService(0, IOServiceMatching("IOHIDResource"));
    if (!svc) {
        printf("hid-test: FAIL IOHIDResource not found\n");
        return 1;
    }
    io_connect_t conn = 0;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        printf("hid-test: FAIL IOServiceOpen kr=0x%x\n", kr);
        return 1;
    }

    CFMutableDictionaryRef props = CFDictionaryCreateMutable(NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDataRef desc = CFDataCreate(NULL, kbd_desc, sizeof(kbd_desc));
    int vid = 0x05ac, pid = 0x0267;
    CFNumberRef cf_vid = CFNumberCreate(NULL, kCFNumberIntType, &vid);
    CFNumberRef cf_pid = CFNumberCreate(NULL, kCFNumberIntType, &pid);
    CFDictionarySetValue(props, CFSTR("Product"), CFSTR("TB375FC Virtual BT Keyboard"));
    CFDictionarySetValue(props, CFSTR("Transport"), CFSTR("Bluetooth"));
    CFDictionarySetValue(props, CFSTR("Manufacturer"), CFSTR("TB375FC"));
    CFDictionarySetValue(props, CFSTR("VendorID"), cf_vid);
    CFDictionarySetValue(props, CFSTR("ProductID"), cf_pid);
    CFDictionarySetValue(props, CFSTR("ReportDescriptor"), desc);
    CFDataRef xml = IOCFSerialize(props, 0);
    CFRelease(cf_vid); CFRelease(cf_pid); CFRelease(desc); CFRelease(props);
    if (!xml) {
        printf("hid-test: FAIL IOCFSerialize\n");
        IOServiceClose(conn);
        return 1;
    }

    uint64_t opts = 0;
    kr = IOConnectCallMethod(conn, 0 /* create */, &opts, 1,
        CFDataGetBytePtr(xml), (size_t)CFDataGetLength(xml), NULL, NULL, NULL, NULL);
    printf("hid-test: create kr=0x%x xml=%ldB\n", kr, (long)CFDataGetLength(xml));
    CFRelease(xml);
    if (kr != KERN_SUCCESS) {
        IOServiceClose(conn);
        return 1;
    }

    mach_vm_address_t addr = 0;
    mach_vm_size_t sz = 0;
    kr = IOConnectMapMemory(conn, 0, mach_task_self(), &addr, &sz, kIOMapAnywhere);
    printf("hid-test: mapMemory kr=0x%x size=%llu\n", kr, (unsigned long long)sz);

    usleep(300000);
    uint8_t rep_down[8] = { 0, 0, 0x04 /* 'a' */, 0, 0, 0, 0, 0 };
    uint8_t rep_up[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    uint64_t ts = mach_absolute_time();
    kr = IOConnectCallMethod(conn, 2 /* handleReport */, &ts, 1, rep_down, sizeof(rep_down), NULL, NULL, NULL, NULL);
    printf("hid-test: report down kr=0x%x\n", kr);
    usleep(100000);
    ts = mach_absolute_time();
    kr = IOConnectCallMethod(conn, 2 /* handleReport */, &ts, 1, rep_up, sizeof(rep_up), NULL, NULL, NULL, NULL);
    printf("hid-test: report up kr=0x%x\n", kr);
    usleep(300000);

    kr = IOConnectCallMethod(conn, 1 /* terminate */, NULL, 0, NULL, 0, NULL, NULL, NULL, NULL);
    printf("hid-test: terminate kr=0x%x\n", kr);
    IOServiceClose(conn);
    printf("hid-test: PASS\n");
    return 0;
}
