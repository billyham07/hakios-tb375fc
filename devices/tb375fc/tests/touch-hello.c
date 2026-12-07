/* Apple-free M3 touch PID1: reads real NT36532 events from /dev/tbtouch0 (no fabricated touches). */
typedef unsigned long u64;
typedef unsigned int u32;
struct event { u32 version, sequence, id, status, x, y, width, pressure; };   /* tb375fc_touch.h ABI */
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
static void nap(void) { long tv[2]={0,5000};call(93,0,0,0,0,(long)tv,0); }
/* sp arrives at argc, 8-byte aligned: align first (HakiOS userland/libmini/start.S). */
void pid1_main(void);
__asm__(".text\n.globl _start\n.p2align 2\n_start:\n"
        "\tmov x0, sp\n\tand sp, x0, #0xfffffffffffffff0\n"
        "\tmov x29, #0\n\tmov x30, #0\n\tbl _pid1_main\n\tbrk #1\n");
void pid1_main(void) {
    console=call(5,(long)"/dev/console",2,0,0,0,0);
    put("\nHello from user space on Darwin!\nI am process ");num(call(20,0,0,0,0,0,0));put(".\n");
    long fd=call(5,(long)"/dev/tbtouch0",0,0,0,0,0);
    if(fd<0) { put("TOUCH: no /dev/tbtouch0 error=");num(-fd);put("\n");goto wait; }
    put("TOUCH: /dev/tbtouch0 open, touch the screen\n");
    struct event e[8];
    u64 total=0,downs=0,ups=0,errors=0,same=0;u32 minx=~0u,maxx=0,miny=~0u,maxy=0;
    u32 lx[16]={0},ly[16]={0};                         /* last position per id: a move to the same pixel is a repeat */
    for(;;) {
        long n=call(3,fd,(long)e,sizeof(e),0,0,0);
        if(n==-35) { nap();continue; }                 /* EWOULDBLOCK: nothing yet */
        if(n<0) { if(errors++<3){put("TOUCH: read error=");num(-n);put("\n");} nap();continue; }
        for(long i=0;i<n/(long)sizeof(e[0]);i++) {
            struct event *v=&e[i];
            if(v->version!=1) { put("TOUCH: FAIL event version\n");goto wait; }
            total++;
            if(v->status==1)downs++;
            if(v->status==0)ups++;
            if(v->status) { if(v->x<minx)minx=v->x; if(v->x>maxx)maxx=v->x; if(v->y<miny)miny=v->y; if(v->y>maxy)maxy=v->y; }
            if(v->id<16) { if(v->status==2&&v->x==lx[v->id]&&v->y==ly[v->id])same++; lx[v->id]=v->x;ly[v->id]=v->y; }
            if(total<=4 || v->status!=2) {
                put("TOUCH: seq=");num(v->sequence);put(" id=");num(v->id);put(" status=");num(v->status);
                put(" x=");num(v->x);put(" y=");num(v->y);put(" p=");num(v->pressure);put("\n");
            }
            if(!(total%100)) {
                put("TOUCH: events=");num(total);put(" downs=");num(downs);put(" ups=");num(ups);put(" same=");num(same);
                put(" x=");num(minx);put("..");num(maxx);put(" y=");num(miny);put("..");num(maxy);put("\n");
            }
        }
    }
 wait:
    for(;;) { long tv[2]={1,0};call(93,0,0,0,0,(long)tv,0); }
}
