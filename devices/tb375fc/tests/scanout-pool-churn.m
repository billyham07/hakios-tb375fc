/* Exercise scanout reservations alongside the ordinary evictable surface cache.
 * Run on the device while CoreAnimation is presenting; inspect protected-pool
 * hits/misses and scanout fallback before/after the run in the USB log. */
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurfaceRef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static IOSurfaceRef makeSurface(unsigned width, unsigned height)
{
    unsigned stride = width * 4;
    return IOSurfaceCreate((__bridge CFDictionaryRef)@{
        (id)kIOSurfaceWidth:@(width), (id)kIOSurfaceHeight:@(height),
        (id)kIOSurfaceBytesPerElement:@4, (id)kIOSurfaceBytesPerRow:@(stride),
        (id)kIOSurfaceAllocSize:@(stride * height),
        (id)kIOSurfacePixelFormat:@((uint32_t)'BGRA')});
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        unsigned cycles = argc > 1 ? (unsigned)atoi(argv[1]) : 24;
        if (cycles < 1 || cycles > 200) return 2;
        setbuf(stdout, NULL);
        for (unsigned c = 0; c < cycles; ++c) {
            IOSurfaceRef ordinary[8] = {};
            for (unsigned i = 0; i < 8; ++i) {
                ordinary[i] = makeSurface(1536 + 16 * ((c + i) % 16), 1024);
                if (!ordinary[i]) return 1;
            }
            for (unsigned i = 0; i < 8; ++i) CFRelease(ordinary[i]);
            IOSurfaceRef frame = makeSurface(2944, 1840);
            if (!frame) return 1;
            if (IOSurfaceLock(frame, 0, NULL)) return 1;
            unsigned char *p = IOSurfaceGetBaseAddress(frame);
            size_t n = IOSurfaceGetAllocSize(frame);
            for (size_t at = 0; at < n; at += 4096) {
                if (p[at]) {
                    fprintf(stderr, "FAIL cycle=%u dirty offset=%zu\n", c, at);
                    return 1;
                }
            }
            memset(p, 0xa5, n);
            if (IOSurfaceUnlock(frame, 0, NULL)) return 1;
            CFRelease(frame);
            printf("PASS churn cycle=%u ordinary=8 full-screen=zeroed\n", c + 1);
        }
        return 0;
    }
}
