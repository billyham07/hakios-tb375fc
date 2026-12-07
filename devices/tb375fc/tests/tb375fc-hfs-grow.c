/* Grow a mounted HFS volume to its device's size (after its device was made larger).
 * usage: tb375fc-hfs-grow MOUNTPOINT RAW-DEVICE */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <stdint.h>
#define DKIOCGETBLOCKSIZE  _IOR('d', 24, uint32_t)   /* sys/disk.h is not in the iOS SDK */
#define DKIOCGETBLOCKCOUNT _IOR('d', 25, uint64_t)
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#define HFSIOC_RESIZE_VOLUME _IOW('h', 2, u_int64_t)
extern int fsctl(const char *, unsigned long, void *, unsigned int);
int main(int argc, char **argv)
{
    if (argc != 3) return 2;
    int fd = open(argv[2], O_RDONLY);
    uint32_t bs = 0; uint64_t count = 0;
    if (fd < 0 || ioctl(fd, DKIOCGETBLOCKSIZE, &bs) || ioctl(fd, DKIOCGETBLOCKCOUNT, &count)) {
        printf("tb375fc-hfs-grow: %s: %s\n", argv[2], strerror(errno)); return 1;
    }
    u_int64_t size = (u_int64_t)bs * count;
    struct statfs before, after;
    statfs(argv[1], &before);
    int r = fsctl(argv[1], HFSIOC_RESIZE_VOLUME, &size, 0);
    int e = errno;
    statfs(argv[1], &after);
    printf("tb375fc-hfs-grow: device %llu bytes; resize=%d errno=%d (%s); blocks %llu -> %llu x %u\n",
        (unsigned long long)size, r, r ? e : 0, r ? strerror(e) : "ok",
        (unsigned long long)before.f_blocks, (unsigned long long)after.f_blocks, (unsigned)after.f_bsize);
    return r ? 1 : 0;
}
