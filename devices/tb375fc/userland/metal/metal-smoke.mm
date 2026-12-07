// SPDX-License-Identifier: MIT
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include "mali_uapi.h"
#include <objc/runtime.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bridge/NativeMetalBridge.h"
static unsigned failures;
static void check(bool ok, const char *message) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", message); fflush(stdout); if (!ok) ++failures;
}
static void mark(uint32_t stage) { printf("bridge stage %#x\n", stage); fflush(stdout); }
static bool clear(id<MTLDevice> device, id<MTLTexture> texture, void *pixels, size_t stride, IOSurfaceRef surface) {
    id<MTLCommandQueue> queue = [device newCommandQueue];
    if (!queue || !texture) return false;
    id<MTLCommandBuffer> buffer = [queue commandBuffer];
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = texture;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(1.0, 0.25, 0.5, 1.0);
    id<MTLRenderCommandEncoder> encoder = [buffer renderCommandEncoderWithDescriptor:pass];
    if (!encoder) return false;
    [encoder endEncoding]; [buffer commit]; [buffer waitUntilCompleted];
    printf("Metal completion: status=%lu error=%s\n", (unsigned long)buffer.status, buffer.error.description.UTF8String ?: "none");
    if (buffer.status != MTLCommandBufferStatusCompleted) return false;
    if (surface) IOSurfaceLock(surface, 0, nullptr);
    else [texture getBytes:pixels bytesPerRow:stride fromRegion:MTLRegionMake2D(0, 0, 64, 64) mipmapLevel:0];
    unsigned bad=0,x0=64,y0=64,x1=0,y1=0,sample=0;
    for (unsigned y=0; y<64; ++y) for (unsigned x=0; x<64; ++x) {
        const unsigned char *p=(const unsigned char *)pixels+y*stride+x*4;
        if (abs((int)p[0]-128)>1 || abs((int)p[1]-64)>1 || p[2]!=255 || p[3]!=255) {
            if (!bad++) sample=*(const unsigned *)p;
            x0=x<x0?x:x0; y0=y<y0?y:y0; x1=x>x1?x:x1; y1=y>y1?y:y1;
        }
    }
    printf("Metal clear: 4096 pixels, bad=%u first=%#x", bad, *(unsigned *)pixels);
    if (bad) printf(" bad box x%u-%u y%u-%u sample=%#x", x0, x1, y0, y1, sample);
    printf("\n");
    if (surface) IOSurfaceUnlock(surface, 0, nullptr);
    return bad==0;
}
// Optional integration check for the CPU-commit timeline. GPU work is deliberately
// offscreen; later tickets finish first, then we cross the 256-slot ring boundary.
static bool commandFence(id<MTLDevice> device, MTLTextureDescriptor *desc) {
    void *h=dlopen("/System/Library/Frameworks/IOKit.framework/IOKit",RTLD_NOW);
    if(!h)return false;
    auto match=(void *(*)(const char *))dlsym(h,"IOServiceMatching");
    auto service=(unsigned (*)(unsigned,void *))dlsym(h,"IOServiceGetMatchingService");
    auto open=(int (*)(unsigned,unsigned,unsigned,unsigned *))dlsym(h,"IOServiceOpen");
    auto release=(int (*)(unsigned))dlsym(h,"IOObjectRelease");
    auto close=(int (*)(unsigned))dlsym(h,"IOServiceClose");
    auto call=(int (*)(unsigned,unsigned,const void *,size_t,void *,size_t *))dlsym(h,"IOConnectCallStructMethod");
    if(!match || !service || !open || !release || !close || !call)return false;
    unsigned port=service(0,match(MALI_SERVICE)),connection=0;
    if(!port)return false;
    int error=open(port,mach_task_self(),0,&connection);release(port);
    if(error)return false;
    auto track=[&](unsigned op,uint64_t ticket,mali_cb_track &out) {
        mali_cb_track in={};in.op=op;in.ticket=ticket;size_t size=sizeof out;
        return !call(connection,MALI_CB_TRACK,&in,sizeof in,&out,&size) && size==sizeof out && out.version==1;
    };
    mali_cb_track state={};bool ok=track(MALI_CB_QUERY,0,state);
    uint64_t retired=state.retired;
    for(unsigned i=0;ok && i<130;++i) {
        mali_cb_track a={},b={};
        ok=track(MALI_CB_BEGIN,0,a) && track(MALI_CB_BEGIN,0,b);
        if(ok && (i==0 || i==129)) {
            unsigned char pixels[64*64*4]={};
            ok=clear(device,[device newTextureWithDescriptor:desc],pixels,256,nullptr);
        }
        ok=ok && track(MALI_CB_END,b.ticket,state) && state.retired==retired;
        ok=ok && track(MALI_CB_QUERY,0,state) && state.retired==retired && state.ticket==b.ticket;
        ok=ok && track(MALI_CB_END,a.ticket,state) && state.retired==b.ticket;
        retired=state.retired;
    }
    printf("CB timeline: retired=%llu, 260 tickets, out-of-order completion and ring wrap %s\n",retired,ok?"OK":"FAIL");
    close(connection);return ok;
}
int main(int argc, char **argv) { @autoreleasepool {
    setbuf(stdout, nullptr); setenv("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 1);
    if (argc<2) { fprintf(stderr,"usage: metal-smoke /path/HakiosMetal.bundle/HakiosMetal [--bridge] [--cb-fence]\n"); return 2; }
    void *bundle=dlopen(argv[1], RTLD_NOW|RTLD_GLOBAL);
    if (!bundle) { fprintf(stderr,"dlopen: %s\n",dlerror()); return 2; }
    auto open=(id (*)(void))dlsym(bundle,"tb375fc_metal_device");
    id<MTLDevice> device=open ? open() : nil;
    check(device!=nil,"Metal device opens on PanVK"); if (!device) return 1;
    printf("Metal device: %s class=%s\n",device.name.UTF8String,object_getClassName(device));
    MTLTextureDescriptor *desc=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:64 height:64 mipmapped:NO];
    desc.storageMode=MTLStorageModeShared; desc.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
    unsigned char pixels[64*64*4]={};
    check(clear(device,[device newTextureWithDescriptor:desc],pixels,256,nullptr),"Metal render pass clear and shared texture readback");
    IOSurfaceRef surface=IOSurfaceCreate((__bridge CFDictionaryRef)@{
        (id)kIOSurfaceWidth:@64,(id)kIOSurfaceHeight:@64,(id)kIOSurfaceBytesPerElement:@4,
        (id)kIOSurfaceBytesPerRow:@256,(id)kIOSurfaceAllocSize:@16384,(id)kIOSurfacePixelFormat:@((uint32_t)'BGRA')});
    check(surface!=nullptr,"IOSurface creation");
    if (surface) {
        id<MTLTexture> texture=[device newTextureWithDescriptor:desc iosurface:surface plane:0];
        check(clear(device,texture,IOSurfaceGetBaseAddress(surface),IOSurfaceGetBytesPerRow(surface),surface),"Metal render directly into imported IOSurface pages");
        CFRelease(surface);
    }
    bool bridge=false,cbFence=false;
    for(int i=2;i<argc;++i){bridge|=!strcmp(argv[i],"--bridge");cbFence|=!strcmp(argv[i],"--cb-fence");}
    if(cbFence)check(commandFence(device,desc),"CPU commit fence, offscreen GPU work, ordered retirement and ticket wrap");
    if (bridge) {
        typedef uint32_t (*Selftest)(const char*,const char*,const uint8_t*,size_t,void(*)(uint32_t),NmbSelftest*);
        auto test=(Selftest)dlsym(bundle,"nmb_selftest"); NmbSelftest result={};
        char icd[1024]; strlcpy(icd,argv[1],sizeof(icd)); char *slash=strrchr(icd,'/'); if(slash)strcpy(slash+1,"libvulkan_panfrost.dylib");
        mkdir("/private/var/tmp/tb375fc-bridge",0700);
        check(test && test(icd,"/private/var/tmp/tb375fc-bridge",nullptr,0,mark,&result)==0,"AIR translation, compute, triangle and host-import bridge selftest");
        printf("bridge result: stage=%#x compute_bad=%u render_bad=%u import_bad=%u message=%s\n",result.stage,result.compute_bad,result.render_bad,result.import_bad,result.message);
    }
    printf("METAL-SMOKE failures=%u\n",failures); return failures?1:0;
} }
