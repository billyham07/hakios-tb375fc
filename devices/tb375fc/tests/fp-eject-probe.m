#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <stdio.h>

static void probe_path(const char *path)
{
    printf("=== PATH: %s ===\n", path);
    struct statfs fs;
    if (statfs(path, &fs) == 0) {
        printf("  statfs: type=%s flags=0x%08x (LOCAL=%d ROOTFS=%d REMOVABLE=%d) on=%s from=%s\n",
            fs.f_fstypename, (unsigned)fs.f_flags,
            (fs.f_flags & MNT_LOCAL) != 0, (fs.f_flags & MNT_ROOTFS) != 0,
            (fs.f_flags & 0x00000001) != 0, fs.f_mntonname, fs.f_mntfromname);
    } else {
        perror("  statfs");
    }
    NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
    NSArray<NSURLResourceKey> *keys = @[
        NSURLVolumeNameKey,
        NSURLVolumeLocalizedNameKey,
        NSURLVolumeLocalizedFormatDescriptionKey,
        NSURLVolumeIsLocalKey,
        NSURLVolumeIsInternalKey,
        NSURLVolumeIsRemovableKey,
        NSURLVolumeIsEjectableKey,
        NSURLVolumeIsRootFileSystemKey,
        NSURLVolumeIsReadOnlyKey,
        NSURLVolumeURLForRemountingKey,
        NSURLVolumeURLKey,
    ];
    NSError *err = nil;
    NSDictionary<NSURLResourceKey, id> *vals = [url resourceValuesForKeys:keys error:&err];
    if (err) printf("  NSURL resourceValues err: %s\n", [[err description] UTF8String]);
    for (NSURLResourceKey k in keys) {
        printf("  %s = %s\n", [k UTF8String], vals[k] ? [[vals[k] description] UTF8String] : "(nil)");
    }
}

static void probe_iomedia(void)
{
    printf("=== IOKit IOMedia ===\n");
    CFMutableDictionaryRef match = IOServiceMatching("IOMedia");
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, match, &it) != KERN_SUCCESS) {
        printf("  IOServiceGetMatchingServices(IOMedia) failed\n");
        return;
    }
    io_service_t svc;
    while ((svc = IOIteratorNext(it)) != 0) {
        CFMutableDictionaryRef props = NULL;
        if (IORegistryEntryCreateCFProperties(svc, &props, kCFAllocatorDefault, 0) == KERN_SUCCESS && props) {
            NSDictionary *d = (__bridge_transfer NSDictionary *)props;
            printf("  IOMedia BSD=%s Removable=%s Ejectable=%s Writable=%s Whole=%s Size=%s Content=%s\n",
                d[@"BSD Name"] ? [[d[@"BSD Name"] description] UTF8String] : "-",
                d[@"Removable"] ? [[d[@"Removable"] description] UTF8String] : "-",
                d[@"Ejectable"] ? [[d[@"Ejectable"] description] UTF8String] : "-",
                d[@"Writable"] ? [[d[@"Writable"] description] UTF8String] : "-",
                d[@"Whole"] ? [[d[@"Whole"] description] UTF8String] : "-",
                d[@"Size"] ? [[d[@"Size"] description] UTF8String] : "-",
                d[@"Content"] ? [[d[@"Content"] description] UTF8String] : "-");
        }
        IOObjectRelease(svc);
    }
    IOObjectRelease(it);
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc > 1) {
            for (int i = 1; i < argc; i++) probe_path(argv[i]);
        } else {
            probe_path("/");
            probe_path("/private/var");
            probe_path("/private/var/mobile/Containers/Shared/AppGroup");
        }
        probe_iomedia();
    }
    return 0;
}
