/* Opt-in, pre-XNU passive reads. Audit: docs/display-readprobe.md.
 * No display writes, arbitrary addresses, page walks, EL2 accesses or new IRQ.
 * NS accessibility and a stalled MMIO transaction are NOT bounded by the timer.
 */
#include "display_readprobe.h"

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3];
}
static int eq(const uint8_t *p,unsigned n,const char *s) {
    unsigned i=0;while(s[i]){if(i>=n || p[i]!=(uint8_t)s[i])return 0;i++;}
    return i<n && !p[i];
}
static int contains(const uint8_t *p,unsigned n,const char *s) {
    unsigned at=0;
    while(at<n){if(eq(p+at,n-at,s))return 1;while(at<n && p[at])at++;at++;}
    return 0;
}
/* Base parser first validates every token/string/bound. This second bounded
 * walk resolves this exact resource graph, including duplicate phandle checks.
 * FDT values never supply an MMIO address to the sampling path. */
enum { REG, PH, POWER, CLOCK, LARB, IOMMU, ID, PCELLS, CCELLS, ICELLS, STATUS, COMPAT, NPROP };
struct prop { const uint8_t *v; unsigned n; };
struct node { struct prop p[NPROP]; unsigned seen; };
static const char names[10][40]={
    "power-controller@1c001000","syscon@14400000","syscon@14600000",
    "smi-larb0@1440c000","smi-larb1@1440d000",
    "smi-larb20@1460c000","smi-larb21@1460d000",
    "disp-ovl0@14402000","disp1-ovl0@14602000","iommu@1e802000"
};
static const char keys[NPROP][24]={
    "reg","phandle","power-domains","clocks","mediatek,larb","iommus",
    "mediatek,larb-id","#power-domain-cells","#clock-cells","#iommu-cells","status","compatible"
};
static int cells(struct prop p,const uint32_t *v,unsigned count) {
    if(p.n!=count*4u)return 0;
    for(unsigned i=0;i<count;i++)if(be32(p.v+4*i)!=v[i])return 0;
    return 1;
}
int display_readprobe_profile_valid(const uint8_t *fdt,uint32_t available) {
    if(!display_profile_valid(fdt,available))return 0;
    struct node nodes[10];
    /* Freestanding image has no libc; a large aggregate initializer lowers to
     * memset on AArch64 even with -fno-builtin. Keep initialization explicit. */
    for(unsigned i=0;i<sizeof nodes;i++)((volatile uint8_t *)nodes)[i]=0;
    uint32_t start=be32(fdt+8),end=start+be32(fdt+36),str=be32(fdt+12);
    unsigned off=start,depth=0;int tags[32];
    for(unsigned pass=0;pass<2;pass++) {
        unsigned refs[10]={0};off=start;depth=0;
        while(off<end) {
            uint32_t token=be32(fdt+off);off+=4;
            if(token==1) {
                unsigned n=0;while(off+n<end && fdt[off+n])n++;
                int tag=-1;
                if(depth==1 && eq(fdt+off,n+1,"soc"))tag=10;
                for(unsigned i=0;i<10;i++)
                    if((i<7?depth==1:depth==2 && tags[depth-1]==10) && eq(fdt+off,n+1,names[i]))tag=(int)i;
                if(!pass && tag>=0 && tag<10 && nodes[tag].seen++)return 0;
                tags[depth++]=tag;off+=(n+4u)&~3u;
            } else if(token==2)depth--;
            else if(token==3) {
                unsigned n=be32(fdt+off),no=be32(fdt+off+4);off+=8;
                const uint8_t *name=fdt+str+no,*v=fdt+off;
                unsigned max=be32(fdt+32)-no;int tag=tags[depth-1];
                if(!pass && tag>=0 && tag<10)for(unsigned k=0;k<NPROP;k++)if(eq(name,max,keys[k])) {
                    if(nodes[tag].p[k].v)return 0;
                    nodes[tag].p[k]=(struct prop){v,n};
                }
                if(pass && (eq(name,max,"phandle") || eq(name,max,"linux,phandle"))) {
                    if(n!=4)return 0;
                    for(unsigned i=0;i<10;i++)if(nodes[i].p[PH].v && be32(v)==be32(nodes[i].p[PH].v)) {
                        if(tag!=(int)i || eq(name,max,"linux,phandle") || ++refs[i]!=1)return 0;
                    }
                }
                off+=(n+3u)&~3u;
            } else if(token==9)break;
        }
        if(!pass) {
            for(unsigned i=0;i<10;i++) {
                if(nodes[i].seen!=1 || !nodes[i].p[REG].v || !nodes[i].p[COMPAT].v)return 0;
                if(nodes[i].p[PH].v && nodes[i].p[PH].n!=4)return 0;
                if(i!=7 && i!=8 && (nodes[i].p[PH].n!=4 || !be32(nodes[i].p[PH].v)))return 0;
                struct prop s=nodes[i].p[STATUS];
                if(s.v && !eq(s.v,s.n,"okay") && !eq(s.v,s.n,"ok"))return 0;
            }
        } else for(unsigned i=0;i<10;i++)if(nodes[i].p[PH].v && refs[i]!=1)return 0;
    }
    static const uint32_t bases[10]={0x1c001000,0x14400000,0x14600000,
        0x1440c000,0x1440d000,0x1460c000,0x1460d000,0x14402000,0x14602000,0x1e802000};
    static const char compat[10][40]={
        "mediatek,mt6897-scpsys","mediatek,mt6897-ovlsys0_config","mediatek,mt6897-ovlsys1_config",
        "mediatek,mt6897-smi-larb","mediatek,mt6897-smi-larb","mediatek,mt6897-smi-larb","mediatek,mt6897-smi-larb",
        "mediatek,mt6897-disp-ovl","mediatek,mt6897-disp-ovl","mediatek,mt6897-disp-iommu"
    };
    for(unsigned i=0;i<10;i++) {
        uint32_t reg[]={0,bases[i],0,0x1000};struct prop p=nodes[i].p[COMPAT];
        if(!cells(nodes[i].p[REG],reg,4) || !contains(p.v,p.n,compat[i]))return 0;
    }
    uint32_t one=1,power=be32(nodes[0].p[PH].v),iommu=be32(nodes[9].p[PH].v);
    if(!cells(nodes[0].p[PCELLS],&one,1) || !cells(nodes[9].p[ICELLS],&one,1))return 0;
    for(unsigned side=0;side<2;side++) {
        uint32_t clock=be32(nodes[1+side].p[PH].v);
        if(!cells(nodes[1+side].p[CCELLS],&one,1))return 0;
        for(unsigned j=0;j<2;j++) {
            unsigned i=3+side*2+j;uint32_t id=side*20+j;
            uint32_t pd[]={power,28+side},cl[]={clock,24,clock,24};
            if(!cells(nodes[i].p[ID],&id,1) || !cells(nodes[i].p[POWER],pd,2) || !cells(nodes[i].p[CLOCK],cl,4))return 0;
        }
        uint32_t a=be32(nodes[3+side*2].p[PH].v),b=be32(nodes[4+side*2].p[PH].v);
        uint32_t larb[]={a,side?0x281u:1u,b,side?0x2a0u:0x20u};
        uint32_t io[]={iommu,side?0x281u:1u,iommu,side?0x280u:0u};
        uint32_t pd[]={power,28+side},cl[]={clock,4};
        if(!cells(nodes[7+side].p[LARB],larb,4) || !cells(nodes[7+side].p[IOMMU],io,4) ||
           !cells(nodes[7+side].p[POWER],pd,2) || !cells(nodes[7+side].p[CLOCK],cl,2))return 0;
    }
    return 1;
}
static const uint16_t offsets[23]={0x00c,0x020,0x024,0x02c,0x324,
    0x030,0x038,0x03c,0x040,0x044,0x04c,0x0c0,0xf40,0xf4c,
    0x050,0x058,0x05c,0x060,0x064,0x06c,0x0e0,0xf60,0xf6c};
static uintptr_t engine_base(unsigned i) {return 0x14402000u+(i/4)*0x200000u+(i%4)*0x1000u;}
static unsigned observed,bad;
static uint32_t seen[6];
void display_readprobe_fingerprint_reset(void) {
    observed=bad=0;for(unsigned i=0;i<6;i++)seen[i]=0;
}
void display_readprobe_observe(uintptr_t address,uint32_t value) {
    for(unsigned i=0;i<8;i++)for(unsigned j=0;j<23;j++)if(address==engine_base(i)+offsets[j]) {
        unsigned bit=i*23+j;uint32_t mask=1u<<(bit%32);
        if(seen[bit/32]&mask)bad=1;seen[bit/32]|=mask;observed++;
        static const uint32_t common[3][5]={
            {0xe00001,0x73005cb,0x7000001,3,0},
            {0xe00001,0x73005cb,0x7000005,0,0},{0xe00000,0,0x3000000,0,0}};
        static const uint32_t active[9]={0x21ff,0x73005cb,0,0x100000,0x2e00,0,1,0,0};
        static const uint32_t inactive[9]={0xff,0,0,0x100000,0,0,0,0,0};
        uint32_t expected;
        if(j<5)expected=common[i%4==0?0:i%4==3?2:1][j];
        else {
            unsigned l=(j-5)/9,k=(j-5)%9;
            expected=(i%4==0?active:inactive)[k];
            if(k==7 && i%4==0)expected=(l?0xfd647000u:0xfc16f000u)+(i/4)*0x16d4u;
            if(k==6)value&=1u; /* FIFO occupancy is live, only enable is config. */
        }
        if(value!=expected)bad=1;return;
    }
}
int display_readprobe_fingerprint_valid(void) {return observed==184 && !bad;}
static const uint16_t config_offsets[2]={0x2d0,0x8f0};
static const uint16_t status_offsets[4]={0x240,0x244,0x24c,0x250};
static const uintptr_t ports[4]={0x1440c384u,0x1440d380u,0x1460c384u,0x1460d380u};
int display_readprobe_mmio_allowed(uintptr_t a) {
    if(display_mmio_allowed(a))return 1;
    for(unsigned i=0;i<4;i++)if(a==ports[i])return 1;
    for(unsigned side=0;side<2;side++) {
        uintptr_t b=engine_base(side*4);
        for(unsigned j=0;j<2;j++)if(a==b+config_offsets[j])return 1;
        for(unsigned j=0;j<4;j++)if(a==b+status_offsets[j])return 1;
    }
    return 0;
}
int display_readprobe_larb_clock_on(uint32_t gates) {return display_clock_on(gates,0) && !(gates&(1u<<24));}
int display_readprobe_capacity(unsigned cap) {return cap>=DISPLAY_LOG_CAP && cap>=DISPLAY_READPROBE_LOG_BOUND;}
_Static_assert(DISPLAY_READPROBE_LOG_BOUND<=DISPLAY_LOG_CAP,"display log budget");
struct output {uint8_t *p;unsigned n,cap,reads,failed;};
static void put(struct output *o,const char *s) {
    while(*s) {if(o->n==o->cap){o->failed=1;return;}o->p[o->n++]=(uint8_t)*s++;}
}
#if defined(__aarch64__) && !defined(STAGE0_UFS_QEMU)
static const uintptr_t power_regs[5]={0x1c001eacu,0x1c001e9cu,0x1c001ea0u,0x1c001ea4u,0x1c001ea8u};
static void hex(struct output *o,uint64_t v,unsigned digits) {
    static const char h[]="0123456789abcdef";put(o,"0x");
    for(int s=(int)digits*4-4;s>=0;s-=4) {char c[2]={h[(v>>s)&15],0};put(o,c);}
}
static uint32_t read_word(struct output *o,uintptr_t a) {
    /* Budget/capacity checks precede the physical read, not just formatting. */
    if(o->failed || o->reads>=DISPLAY_READPROBE_MAX_READS || o->cap-o->n<22 || !display_readprobe_mmio_allowed(a))
        for(;;)__asm__ volatile("wfe");
    uint32_t v=*(volatile const uint32_t *)a;__asm__ volatile("dmb sy":::"memory");
    o->reads++;hex(o,a,8);put(o,"=");hex(o,v,8);put(o," ");return v;
}
static uint64_t ticks(void) {uint64_t t;__asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(t));return t;}
static int wait_until(uint64_t start,uint64_t offset) {
    for(unsigned i=0;i<DISPLAY_READPROBE_WAIT_LIMIT;i++)if(ticks()-start>=offset)return 1;
    return 0;
}
/* Read SPM first. Never read a CG in an unproven domain. New extension stops
 * if either side is unavailable; no fallback to stale guards or partial data. */
static int guards(struct output *o,uint32_t gates[2]) {
    uint32_t p[5];for(unsigned i=0;i<5;i++)p[i]=read_word(o,power_regs[i]);put(o,"\n");
    for(unsigned i=0;i<5;i++)if(!display_power_on(p[i]))return 0;
    for(unsigned i=0;i<2;i++)gates[i]=read_word(o,0x14400100u+i*0x200000u);put(o,"\n");
    return display_clock_on(gates[0],0) && display_clock_on(gates[1],0);
}
#endif
static const uint8_t *handoff_fdt;
void display_readprobe_set_fdt(const uint8_t *fdt) {handoff_fdt=fdt;}
unsigned display_readprobe_log(uint8_t *log,unsigned cap) {
    struct output o={log,0,cap,191,0};
    if(!log || !display_readprobe_capacity(cap))return 0;
#if defined(__aarch64__) && !defined(STAGE0_UFS_QEMU)
    uint64_t el,sctlr,frq;
    __asm__ volatile("mrs %0,CurrentEL; mrs %1,sctlr_el1; mrs %2,cntfrq_el0":"=r"(el),"=r"(sctlr),"=r"(frq));
    if(el!=4 || (sctlr&0x1005) || (uintptr_t)handoff_fdt!=0x47c80000u || frq!=13000000 ||
       !display_readprobe_profile_valid(handoff_fdt,0x100000u)) {
        put(&o,"display-readprobe-v2: refused entry-fdt-or-counter; reads=0 writes=0\n");return o.n;
    }
#endif
    display_readprobe_fingerprint_reset();
    o.n=display_snapshot_log(log,cap);
    put(&o,"display-readprobe-v2: phase=consumed-request-pre-xnu writes=0 dma-addresses=opaque\n");
#if !defined(__aarch64__) || defined(STAGE0_UFS_QEMU)
    put(&o,"display-readprobe: skipped platform-no-physical-mmio reads=0\n");
#else
    if(!display_readprobe_fingerprint_valid()) {
        put(&o,"display-readprobe: refused configuration-fingerprint; extension-reads=0\n");return o.n;
    }
    uint64_t start=0;
    for(unsigned round=0;round<3;round++) {
        if(round && !wait_until(start,(uint64_t)round*26000u)) {
            put(&o,"display-readprobe: refused counter-wait-bound\n");break;
        }
        uint32_t gates[2];
        if(!guards(&o,gates)) {put(&o,"display-readprobe: refused fresh-power-or-clock\n");break;}
        if(!round) {
            if(!display_readprobe_larb_clock_on(gates[0]) || !display_readprobe_larb_clock_on(gates[1])) {
                put(&o,"display-readprobe: refused larb-clock-bit24\n");break;
            }
            for(unsigned side=0;side<2;side++)for(unsigned j=0;j<2;j++)read_word(&o,engine_base(side*4)+config_offsets[j]);
            put(&o,"\n");for(unsigned j=0;j<4;j++)read_word(&o,ports[j]);put(&o,"\n");
            start=ticks();
        }
        uint64_t before=ticks(),elapsed=before-start;
        put(&o,"display-readprobe-round: index=");hex(&o,round,2);put(&o," cntpct-begin=");hex(&o,before,16);
        put(&o," elapsed=");hex(&o,elapsed,16);put(&o," late=");
        hex(&o,elapsed>(uint64_t)round*26000u+2600u,2);put(&o,"\n");
        for(unsigned side=0;side<2;side++)for(unsigned j=0;j<4;j++)read_word(&o,engine_base(side*4)+status_offsets[j]);
        put(&o,"\ndisplay-readprobe-round-end: cntpct=");hex(&o,ticks(),16);put(&o,"\n");
    }
    put(&o,"display-readprobe: read-count=");hex(&o,o.reads,4);
    put(&o," scanout-verified=0 physical-fb-verified=0\n");
#endif
    return o.n;
}
