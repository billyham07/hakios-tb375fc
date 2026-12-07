/* Apple-free M2b PID1; actual BSD reads, no fabricated key events. */
typedef unsigned long u64;
typedef unsigned int u32;
struct event { u32 version,sequence,page,usage,down,raw; };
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
static void num(u64 n) { char s[24];unsigned i=sizeof(s);s[--i]=0;do{s[--i]='0'+n%10;n/=10;}while(n);put(s+i); }
static void nap(void) { long tv[2]={0,10000};call(93,0,0,0,0,(long)tv,0); }
/* sp arrives at argc, 8-byte aligned: align first (HakiOS userland/libmini/start.S). */
void pid1_main(void);
__asm__(".text\n.globl _start\n.p2align 2\n_start:\n"
        "\tmov x0, sp\n\tand sp, x0, #0xfffffffffffffff0\n"
        "\tmov x29, #0\n\tmov x30, #0\n\tbl _pid1_main\n\tbrk #1\n");
void pid1_main(void) {
    console=call(5,(long)"/dev/console",2,0,0,0,0);
    put("\nHello from user space on Darwin!\nI am process ");num(call(20,0,0,0,0,0,0));
    put(", uid ");num(call(24,0,0,0,0,0,0));put(", console fd ");num(console);put(".\n");
    long fd=call(5,(long)"/dev/tbkey0",0,0,0,0,0); struct event e;
    if(fd<0) { put("M2b: no physical event device; no input acceptance\n");goto wait; }
    if(call(5,(long)"/dev/tbkey0",1,0,0,0,0)!=-30 ||
       call(3,fd,(long)&e,sizeof(e)-1,0,0,0)!=-22 ||
       call(54,fd,0x20007801,(long)&e,0,0,0)!=-25) {
        put("M2b: FAIL negative paths\n");goto wait;
    }
    put("M2b: negatives passed write-open short-read ioctl\n");
    for(unsigned seq=1;;) {
        long n=call(3,fd,(long)&e,sizeof(e),0,0,0);
        if(n==-35) { nap();continue; }
        if(n!=sizeof(e) || e.version!=1 || e.sequence!=seq || e.page!=12 ||
           e.usage!=234 || e.down!=(seq&1)) {
            put("M2b: FAIL event ABI/order n=");if(n<0){put("-");num(-n);}else num(n);
            put(" seq=");num(e.sequence);put(" want=");num(seq);put(" down=");num(e.down);
            put(" usage=");num(e.usage);put(" raw=");num(e.raw);put("\n");goto wait;
        }
        put("M2b: PID1 event seq=");num(e.sequence);put(" page=12 usage=234 down=");num(e.down);put("\n");
        if(seq++==2) { put("M2b: physical down-up received; awaiting bounded return\n");goto wait; }
        nap();
    }
 wait:
    for(;;) { long tv[2]={1,0};call(93,0,0,0,0,(long)tv,0); }
}
