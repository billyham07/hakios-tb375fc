/* Apple-free PID1 for the M2c read-only APFS root, no libc or dyld.
 * Syscalls/statfs64 layout: this tree's bsd/kern/syscalls.master, sys/mount.h.
 * The image builder supplies the file bytes, never an injected success log.
 */
typedef unsigned long u64;
typedef unsigned int u32;
/* The freestanding compiler deliberately has no SDK headers. Mirror only the
 * verified Darwin statfs64 ABI; no kernel-only structures or libc calls. */
struct statfs {
    u32 f_bsize; int f_iosize;
    u64 f_blocks, f_bfree, f_bavail, f_files, f_ffree;
    int f_fsid[2];
    u32 f_owner, f_type, f_flags, f_fssubtype;
    char f_fstypename[16], f_mntonname[1024], f_mntfromname[1024];
    u32 f_flags_ext, f_reserved[7];
};
_Static_assert(sizeof(struct statfs)==2168,"Darwin statfs64 ABI");
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0x0200
#define O_TRUNC 0x0400
#define MNT_RDONLY 1
#define EROFS 30
#define EBADF 9
static long call(long nr,long a,long b,long c,long d,long e,long f) {
    register long x16 __asm__("x16")=nr;
    register long x0 __asm__("x0")=a,x1 __asm__("x1")=b,x2 __asm__("x2")=c;
    register long x3 __asm__("x3")=d,x4 __asm__("x4")=e,x5 __asm__("x5")=f;
    __asm__ volatile("svc #0x80\n\tcneg x0,x0,cs" : "+r"(x0),"+r"(x1),"+r"(x2),"+r"(x3),"+r"(x4),"+r"(x5) : "r"(x16) : "memory","cc");
    return x0;
}
static unsigned len(const char *s) { unsigned n=0;while(s[n])n++;return n; }
static int equal(const char *a,const char *b) { while(*a && *a==*b){a++;b++;}return *a==*b; }
static int console;
static void put(const char *s) { call(4,console,(long)s,len(s),0,0,0); }
static void number(u64 n) { char s[24];unsigned i=sizeof(s);s[--i]=0;do{s[--i]='0'+n%10;n/=10;}while(n);put(s+i); }
static void fail(const char *where,long error) { put("M2c: FAIL ");put(where);put(" error=");if(error<0){put("-");error=-error;}number(error);put("\n"); }
static unsigned char bytes[8195];
static struct statfs fs;
static const char marker[]="TB375FC M2c: Apple-free read-only APFS root\n";
static const char proof[]="/usr/share/tb375fc/proof.bin";
static int pattern(unsigned off,unsigned n) {
    for(unsigned i=0;i<n;i++) {
        unsigned p=off+i;
        if(bytes[i] != (unsigned char)(p*37+(p>>8)+11)) return 0;
    }
    return 1;
}
#define EXPECT(name,expr,want) do { long got=(expr); if(got!=(want)){fail(name,got);goto wait;} } while(0)
/* The kernel enters with sp at argc (only 8-byte aligned): align before any C frame,
 * as HakiOS userland/libmini/start.S does. Without it the first stp faulted on hardware
 * (EXC_ARM_SP_ALIGN, ESR EC 0x26, sp 0x16fdffe58; devloop 20261107T131252Z). */
void pid1_main(void);
__asm__(".text\n.globl _start\n.p2align 2\n_start:\n"
        "\tmov x0, sp\n\tand sp, x0, #0xfffffffffffffff0\n"
        "\tmov x29, #0\n\tmov x30, #0\n\tbl _pid1_main\n\tbrk #1\n");
void pid1_main(void) {
    console=call(5,(long)"/dev/console",O_RDWR,0,0,0,0);
    put("\nHello from user space on Darwin!\nI am process ");number(call(20,0,0,0,0,0,0));
    put(", uid ");number(call(24,0,0,0,0,0,0));put(", console fd ");number(console);put(".\n");
    EXPECT("statfs-root",call(345,(long)"/",(long)&fs,0,0,0,0),0);
    if(!equal(fs.f_fstypename,"apfs") || !equal(fs.f_mntonname,"/") ||
       !equal(fs.f_mntfromname,"root_device") || !(fs.f_flags&MNT_RDONLY)) {fail("root-not-readonly-apfs",-1);goto wait;}
    /* vfs_mountroot initializes the source label to root_device; the harness
     * matches this actual fsid to IOFindBSDRoot\'s md0 major/minor log. */
    put("M2c: root=apfs source=");put(fs.f_mntfromname);
    put(" mount=/ readonly=1 fsid=");number((u32)fs.f_fsid[0]);put("\n");
    long fd=call(5,(long)"/etc/m2c-root.txt",O_RDONLY,0,0,0,0);
    if(fd<0){fail("open-marker",fd);goto wait;}
    EXPECT("marker-read",call(3,fd,(long)bytes,sizeof(bytes),0,0,0),sizeof(marker)-1);
    for(unsigned i=0;i<sizeof(marker)-1;i++) if(bytes[i]!=(unsigned char)marker[i]) {fail("marker-content",-1);goto wait;}
    EXPECT("marker-close",call(6,fd,0,0,0,0,0),0);
    fd=call(5,(long)proof,O_RDONLY,0,0,0,0);
    if(fd<0){fail("open-proof",fd);goto wait;}
    unsigned off=0;
    while(off<65537) {
        unsigned n=65537-off;if(n>sizeof(bytes))n=sizeof(bytes);
        EXPECT("proof-read",call(3,fd,(long)bytes,n,0,0,0),n);
        if(!pattern(off,n)){fail("proof-content",off);goto wait;}
        off+=n;
    }
    EXPECT("proof-eof",call(3,fd,(long)bytes,1,0,0,0),0);
    EXPECT("proof-pread-unaligned",call(153,fd,(long)bytes,sizeof(bytes),4093,0,0),sizeof(bytes));
    if(!pattern(4093,sizeof(bytes))){fail("proof-unaligned-content",-1);goto wait;}
    EXPECT("proof-pread-tail",call(153,fd,(long)bytes,17,65536,0,0),1);
    if(!pattern(65536,1)){fail("proof-tail-content",-1);goto wait;}
    put("M2c: file-read bytes=65537 unaligned=8195 tail=1 eof=0 pattern=passed\n");
    EXPECT("proof-link-read",call(58,(long)"/etc/m2c-proof",(long)bytes,sizeof(bytes),0,0,0),sizeof(proof)-1);
    for(unsigned i=0;i<sizeof(proof)-1;i++) if(bytes[i]!=(unsigned char)proof[i]){fail("link-target",-1);goto wait;}
    long link=call(5,(long)"/etc/m2c-proof",O_RDONLY,0,0,0,0);
    if(link<0){fail("open-link",link);goto wait;}
    EXPECT("link-content",call(3,link,(long)bytes,sizeof(bytes),0,0,0),sizeof(bytes));
    if(!pattern(0,sizeof(bytes))){fail("link-content-pattern",-1);goto wait;}
    EXPECT("link-close",call(6,link,0,0,0,0,0),0);
    put("M2c: symlink-readlink-and-follow=passed\n");
    EXPECT("open-write",call(5,(long)proof,O_WRONLY,0,0,0,0),-EROFS);
    EXPECT("open-truncate",call(5,(long)proof,O_RDWR|O_TRUNC,0,0,0,0),-EROFS);
    EXPECT("create",call(5,(long)"/etc/m2c-forbidden",O_WRONLY|O_CREAT,0600,0,0,0),-EROFS);
    EXPECT("unlink",call(10,(long)proof,0,0,0,0,0),-EROFS);
    EXPECT("write-read-fd",call(4,fd,(long)bytes,1,0,0,0),-EBADF);
    EXPECT("proof-after-rejected-writes",call(153,fd,(long)bytes,sizeof(bytes),0,0,0),sizeof(bytes));
    if(!pattern(0,sizeof(bytes))){fail("proof-changed",-1);goto wait;}
    EXPECT("close-proof",call(6,fd,0,0,0,0,0),0);
    put("M2c: negatives=passed write-open truncate create unlink write-fd reread\n");
    /* M3 large root (mrdump): a big pattern file, sampled across its whole length. */
    long big=call(5,(long)"/usr/share/tb375fc/big.bin",O_RDONLY,0,0,0,0);
    if(big>=0) {
        long size=call(199,big,0,2,0,0,0);                     /* lseek SEEK_END */
        if(size<4096){fail("big-size",size);goto wait;}
        unsigned samples=0;
        for(unsigned k=0;k<=16;k++) {
            long at=k<16 ? (size/16)*k/4096*4096 : size-4096;
            EXPECT("big-pread",call(153,big,(long)bytes,4096,at,0,0),4096);
            if(!pattern((unsigned)at,4096)){fail("big-content",at);goto wait;}
            samples++;
        }
        put("M2c: big-file bytes=");number((u32)size);put(" samples=");number(samples);put(" pattern=passed\n");
        /* Sequential throughput of the root device: 2 MiB from the start, timed (the 8 s return cut 32 MiB off). */
        long tv0[2]={0,0},tv1[2]={0,0};
        call(116,(long)tv0,0,0,0,0,0);                         /* gettimeofday */
        unsigned long done=0;
        while(done<(2ul<<20) && done<(unsigned long)size) {
            long got=call(153,big,(long)bytes,4096,(long)done,0,0);
            if(got!=4096){fail("big-seq",got);goto wait;}
            done+=4096;
        }
        call(116,(long)tv1,0,0,0,0,0);
        long us=(tv1[0]-tv0[0])*1000000+(tv1[1]-tv0[1]);
        put("M2c: big-seq bytes=");number(done);put(" us=");number((u64)us);
        put(" KiB/s=");number(us>0 ? (u64)(done/1024)*1000000/(u64)us : 0);put("\n");
        EXPECT("big-close",call(6,big,0,0,0,0,0),0);
    }
    put("M2c: readonly-root acceptance=passed apple-userland=0 storage=ramdisk\n");
 wait:
    /* Never exit PID1, including on failure: keep the established timer return. */
    for(;;) { long tv[2]={1,0};call(93,0,0,0,0,(long)tv,0); }
}
