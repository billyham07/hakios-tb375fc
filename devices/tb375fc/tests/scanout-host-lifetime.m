/* Exercise reserved AND ordinary allocations while only Mali's host BO and
 * a VM alias remain. A new VA descriptor must retain the original allocation,
 * or pool/cache reuse corrupts the alias after CFRelease(). */
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurfaceRef.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
/* Private MIG routines exported by libSystem on iOS (SDK hides mach_vm.h). */
extern kern_return_t mach_vm_remap(vm_map_t, mach_vm_address_t *, mach_vm_size_t,
    mach_vm_offset_t, int, vm_map_t, mach_vm_address_t, boolean_t,
    vm_prot_t *, vm_prot_t *, vm_inherit_t);
extern kern_return_t mach_vm_deallocate(vm_map_t, mach_vm_address_t, mach_vm_size_t);
#include <stdio.h>
#include <string.h>
#include "mali_uapi.h"

static IOSurfaceRef surface(void) {
    return IOSurfaceCreate((__bridge CFDictionaryRef)@{
        (id)kIOSurfaceWidth:@2944, (id)kIOSurfaceHeight:@1840,
        (id)kIOSurfaceBytesPerElement:@4, (id)kIOSurfaceBytesPerRow:@11776,
        (id)kIOSurfaceAllocSize:@21667840,
        (id)kIOSurfacePixelFormat:@((uint32_t)'BGRA')});
}
int main(void) { @autoreleasepool {
    setbuf(stdout, NULL);
    io_service_t svc = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching(MALI_SERVICE));
    io_connect_t connection = 0;
    if (!svc || IOServiceOpen(svc, mach_task_self(), 0, &connection)) return 1;
    IOObjectRelease(svc);
    mach_vm_address_t alias[4] = {};
    mach_vm_size_t bytes[4] = {};
    struct mali_bo_create_out bo[4] = {};
    for (unsigned i=0; i<4; ++i) {
        IOSurfaceRef s = surface();
        if (!s || IOSurfaceLock(s, 0, NULL)) return 2;
        void *p = IOSurfaceGetBaseAddress(s);
        bytes[i] = (IOSurfaceGetAllocSize(s) + vm_page_size - 1) & ~(mach_vm_size_t)(vm_page_size - 1);
        memset(p, 0x71+i, IOSurfaceGetAllocSize(s));
        vm_prot_t cur, max;
        if (mach_vm_remap(mach_task_self(), &alias[i], bytes[i], 0, VM_FLAGS_ANYWHERE,
            mach_task_self(), (mach_vm_address_t)p, FALSE, &cur, &max, VM_INHERIT_NONE)) return 3;
        struct mali_bo_create_host_in in = {(uint64_t)p, bytes[i], 0, 0};
        size_t n = sizeof(bo[i]);
        if (IOConnectCallStructMethod(connection, MALI_BO_CREATE_HOST, &in, sizeof(in), &bo[i], &n)) return 4;
        IOSurfaceUnlock(s, 0, NULL);
        CFRelease(s);
    }
    for (unsigned round=0; round<24; ++round) {
        IOSurfaceRef s[8] = {};
        for (unsigned i=0; i<8; ++i) {
            s[i] = surface();
            if (!s[i] || IOSurfaceLock(s[i], 0, NULL)) return 5;
            memset(IOSurfaceGetBaseAddress(s[i]), 0xa5, IOSurfaceGetAllocSize(s[i]));
            IOSurfaceUnlock(s[i], 0, NULL);
        }
        for (unsigned i=0; i<8; ++i) CFRelease(s[i]);
        for (unsigned i=0; i<4; ++i) {
            const unsigned char *p = (const unsigned char *)alias[i];
            for (size_t at=0; at<21667840; at+=4096) {
                if (p[at] != 0x71+i) {
                    printf("FAIL retained host BO round=%u buffer=%u offset=%zu value=%#x\n", round, i, at, p[at]);
                    return 6;
                }
            }
        }
    }
    for (unsigned i=0; i<4; ++i) {
        mach_vm_deallocate(mach_task_self(), alias[i], bytes[i]);
        struct mali_bo_destroy_in in = {bo[i].handle, 0};
        if (IOConnectCallStructMethod(connection, MALI_BO_DESTROY, &in, sizeof(in), NULL, NULL)) return 7;
    }
    IOServiceClose(connection);
    puts("PASS retained host BO: 4 imports, 24 rounds/192 replacement surfaces, aliases unchanged, BOs released");
    return 0;
} }
