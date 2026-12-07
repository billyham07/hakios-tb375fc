/* Apple-free M2a PID1: real BSD block/raw reads, no libc/dyld. */
typedef unsigned long u64;
typedef unsigned int u32;
static long call(long nr,long a,long b,long c,long d,long e,long f) {
    register long x16 __asm__("x16")=nr;
    register long x0 __asm__("x0")=a,x1 __asm__("x1")=b,x2 __asm__("x2")=c;
    register long x3 __asm__("x3")=d,x4 __asm__("x4")=e,x5 __asm__("x5")=f;
    __asm__ volatile("svc #0x80\n\tcneg x0,x0,cs" : "+r"(x0),"+r"(x1),"+r"(x2),"+r"(x3),"+r"(x4),"+r"(x5) : "r"(x16) : "memory","cc");
    return x0;
}
static unsigned len(const char *s) { unsigned n=0;while(s[n])n++;return n; }
static int console;
static void put(const char *s) { call(4,console,(long)s,len(s),0,0,0); }
static void number(u64 n) { char s[24];unsigned i=sizeof(s);s[--i]=0;do{s[--i]='0'+n%10;n/=10;}while(n);put(s+i); }
static u32 crc32(const unsigned char *p,unsigned n) {
    u32 c=~0u;while(n--){c^=*p++;for(unsigned b=0;b<8;b++)c=c>>1^(0xedb88320u&(0u-(c&1)));}return ~c;
}
static unsigned char bytes[4096];
static void fail(const char *where,long error) { put("M2a: FAIL ");put(where);put(" error=");if(error<0){put("-");error=-error;}number(error);put("\n"); }
void start(void) {
    console=call(5,(long)"/dev/console",2,0,0,0,0);
    put("\nHello from user space on Darwin!\nI am process ");number(call(20,0,0,0,0,0,0));
    put(", uid ");number(call(24,0,0,0,0,0,0));put(", console fd ");number(console);put(".\n");
    long raw=call(5,(long)"/dev/rtbufs0",0,0,0,0,0);
    long block=call(5,(long)"/dev/tbufs0",0,0,0,0,0);
    if(raw<0 || block<0) { fail("open",raw<0?raw:block);goto wait; }
    u32 writable=1,blocksize=0;u64 blocks=0;
    if(call(54,raw,0x4004641d,(long)&writable,0,0,0) || writable ||
       call(54,raw,0x40046418,(long)&blocksize,0,0,0) || blocksize!=512 ||
       call(54,raw,0x40086419,(long)&blocks,0,0,0) || blocks!=8) {fail("ioctl",-1);goto wait;}
    long n=call(3,raw,(long)bytes,sizeof(bytes),0,0,0);
    if(n!=sizeof(bytes)) {fail("raw-read",n);goto wait;}
    u32 crc=crc32(bytes,sizeof(bytes));
    put("M2a: raw-read bytes=4096 crc=");number(crc);put("\n");
    n=call(3,block,(long)bytes,sizeof(bytes),0,0,0);
    if(n!=sizeof(bytes) || crc32(bytes,sizeof(bytes))!=crc) {fail("block-read",n);goto wait;}
    put("M2a: block-read bytes=4096 crc=");number(crc);put("\n");
    /* Root still cannot get a write descriptor; a write on a read descriptor
     * must return EBADF. Bounds check uses uncached raw I/O, not buffer cache. */
#define EXPECT(name,expr,want) do { long got=(expr); if(got!=(want)){fail(name,got);goto wait;} } while(0)
    EXPECT("raw-write-open",call(5,(long)"/dev/rtbufs0",1,0,0,0,0),-30);
    EXPECT("block-write-open",call(5,(long)"/dev/tbufs0",2,0,0,0,0),-30);
    EXPECT("write-syscall",call(4,raw,(long)bytes,512,0,0,0),-9);
    EXPECT("seek-oob",call(199,raw,8192,0,0,0,0),8192);
    EXPECT("read-oob",call(3,raw,(long)bytes,512,0,0,0),-22);
    EXPECT("seek-before-fault",call(199,raw,0,0,0,0,0),0);
    EXPECT("usercopy-fault",call(3,raw,1,512,0,0,0),-14);
    EXPECT("seek-after-fault",call(199,raw,0,0,0,0,0),0);
    EXPECT("read-after-fault",call(3,raw,(long)bytes,4096,0,0,0),4096);
    if(crc32(bytes,4096)!=crc){fail("read-after-fault-crc",-1);goto wait;}
#undef EXPECT
    put("M2a: negatives=passed readonly-ioctl write-open write-syscall bounds usercopy-recovery\n");
 wait:
    /* Normal timer return, never exit PID1, including on a test failure. */
    for(;;) { long tv[2]={1,0};call(93,0,0,0,0,(long)tv,0); }
}
