/* Passive configuration reads, not proof of scanout or a framebuffer mapping.
 * Audited offsets/guards: docs/display-registers.md. No INTSTA, reset, clock,
 * SMMU, framebuffer or other display write; DMA addresses stay opaque.
 */
#include "display_snapshot.h"
#ifdef STAGE0_DISPLAY_READPROBE
#include "display_readprobe.h"
#endif

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3];
}
static unsigned bounded(const uint8_t *p,unsigned n) {
    unsigned i=0;while(i<n && p[i])i++;return i;
}
static int eq(const uint8_t *p,unsigned n,const char *s) {
    unsigned i=0;while(s[i]){if(i>=n || p[i]!=(uint8_t)s[i])return 0;i++;}
    return i<n && !p[i];
}
static const char ovl_names[8][32]={
    "disp-ovl0@14402000","disp-ovl1@14403000","disp-ovl2@14404000","disp-ovl3@14405000",
    "disp1-ovl0@14602000","disp1-ovl1@14603000","disp1-ovl2@14604000","disp1-ovl3@14605000"
};
static uintptr_t engine_base(unsigned i) {
    return (uintptr_t)0x14402000u+(i/4)*0x200000u+(i%4)*0x1000u;
}
static int reg_eq(const uint8_t *p,unsigned n,uint32_t base,uint32_t size) {
    return n==16 && !be32(p) && be32(p+4)==base && !be32(p+8) && be32(p+12)==size;
}
/* This is an exact supported FDT profile, not a general FDT library. Walk the
 * entire bounded structure, reject duplicate required properties and malformed
 * nesting/strings. Unknown well-formed nodes/properties are left untouched. */
int display_profile_valid(const uint8_t *fdt,uint32_t available) {
    if(!fdt || available<40 || be32(fdt)!=0xd00dfeedu)return 0;
    uint32_t total=be32(fdt+4),off=be32(fdt+8),strings=be32(fdt+12);
    uint32_t ns=be32(fdt+32),nb=be32(fdt+36);
    if(total<40 || total>available || total>0x100000u || be32(fdt+20)!=17 ||
       be32(fdt+24)>17 || off<40 || (off&3) || strings<40 ||
       off>total || nb>total-off || strings>total || ns>total-strings ||
       !nb || !ns || !(off+nb<=strings || strings+ns<=off))return 0;
    unsigned depth=0,root_seen=0;int tags[32];uint32_t seen=0,end=off+nb;
    while(off<=end && end-off>=4) {
        uint32_t token=be32(fdt+off);off+=4;
        if(token==1) {
            unsigned n=bounded(fdt+off,end-off);
            if(n==end-off || depth==32 || n+1u> end-off)return 0;
            int tag=-1,parent=depth?tags[depth-1]:-1;
            if(!depth){if(root_seen++ || n)return 0;tag=0;}
            if(depth==1) {
                if(eq(fdt+off,n+1,"chosen"))tag=1;
                if(eq(fdt+off,n+1,"reserved-memory"))tag=2;
                if(eq(fdt+off,n+1,"soc"))tag=3;
                if(eq(fdt+off,n+1,"power-controller@1c001000"))tag=5;
                if(eq(fdt+off,n+1,"syscon@14400000"))tag=6;
                if(eq(fdt+off,n+1,"syscon@14600000"))tag=7;
            }
            if(depth==2 && parent==2 && eq(fdt+off,n+1,"mblock-14-framebuffer"))tag=4;
            if(depth==2 && parent==3)
                for(unsigned i=0;i<8;i++)if(eq(fdt+off,n+1,ovl_names[i]))tag=8+(int)i;
            unsigned pad=(n+4u)&~3u;if(pad>end-off)return 0;
            off+=pad;tags[depth++]=tag;
        } else if(token==2) {
            if(!depth)return 0;depth--;
        } else if(token==3) {
            if(!depth || end-off<8)return 0;
            uint32_t n=be32(fdt+off),nameoff=be32(fdt+off+4);off+=8;
            if(nameoff>=ns || n>end-off || n>0xfffffffcu)return 0;
            const uint8_t *name=fdt+strings+nameoff,*v=fdt+off;unsigned max=ns-nameoff;
            if(bounded(name,max)==max)return 0;
            int bit=-1,ok=0,tag=tags[depth-1];
            if(tag==0 && eq(name,max,"compatible")){bit=0;ok=eq(v,n,"mediatek,MT6897");}
            if(tag==1) {
                if(eq(name,max,"atag,videolfb-fb_base_l")){bit=1;ok=n==4 && be32(v)==0xfc16f000u;}
                if(eq(name,max,"atag,videolfb-fb_base_h")){bit=2;ok=n==4 && !be32(v);}
                if(eq(name,max,"atag,videolfb-vramSize")){bit=3;ok=n==4 && be32(v)==0x3e90000u;}
            }
            if(eq(name,max,"reg")) {
                if(tag==4){bit=4;ok=reg_eq(v,n,0xfc16f000u,0x3e90000u);}
                if(tag==5){bit=5;ok=reg_eq(v,n,0x1c001000u,0x1000);}
                if(tag==6 || tag==7){bit=tag;ok=reg_eq(v,n,0x14400000u+(tag==7?0x200000u:0),0x1000);}
                if(tag>=8){bit=tag;ok=reg_eq(v,n,(uint32_t)engine_base((unsigned)tag-8),0x1000);}
            }
            if(bit>=0){uint32_t mask=1u<<(unsigned)bit;if(!ok || (seen&mask))return 0;seen|=mask;}
            uint32_t pad=(n+3u)&~3u;if(pad>end-off)return 0;off+=pad;
        } else if(token==9) {
            return !depth && root_seen==1 && off==end && seen==0xffffu;
        } else if(token!=4)return 0;
    }
    return 0;
}
/* Require both hardware acknowledgements AND an unisolated/reset-released,
 * clock-enabled software state. More conservative than the kernel's high-bit
 * test; false negatives mean skipped reads, never powering anything up. */
int display_power_on(uint32_t control) {
    return (control&0xc000001fu)==0xc000000du;
}
int display_clock_on(uint32_t gates,unsigned engine) {
    return engine<4 && !(gates&((1u<<0)|(1u<<(engine+4))));
}
static const uint16_t common_regs[]={0x00c,0x020,0x024,0x02c,0x324};
static const uint16_t layer_regs[]={0x030,0x038,0x03c,0x040,0x044,0x04c,0x0c0,0xf40,0xf4c};
static const uintptr_t power_regs[]={0x1c001eacu,0x1c001e9cu,0x1c001ea0u,0x1c001ea4u,0x1c001ea8u};
int display_mmio_allowed(uintptr_t address) {
    if(address&3)return 0;
    for(unsigned i=0;i<5;i++)if(address==power_regs[i])return 1;
    if(address==0x14400100u || address==0x14600100u)return 1;
    for(unsigned i=0;i<8;i++) {
        uintptr_t base=engine_base(i);
        for(unsigned j=0;j<sizeof common_regs/sizeof *common_regs;j++)if(address==base+common_regs[j])return 1;
        for(unsigned l=0;l<2;l++)
            for(unsigned j=0;j<sizeof layer_regs/sizeof *layer_regs;j++)if(address==base+layer_regs[j]+l*0x20u)return 1;
    }
    return 0;
}
struct output { uint8_t *p;unsigned n,cap; };
static void put(struct output *o,const char *s) {
    while(*s && o->n<o->cap)o->p[o->n++]=(uint8_t)*s++;
}
#if defined(__aarch64__) && !defined(STAGE0_UFS_QEMU)
static void hex(struct output *o,uint64_t v,unsigned digits) {
    static const char h[]="0123456789abcdef";put(o,"0x");
    for(int s=(int)digits*4-4;s>=0;s-=4)if(o->n<o->cap)o->p[o->n++]=(uint8_t)h[(v>>s)&15];
}
static uint32_t read_config(uintptr_t address) {
    /* Only callers constructing addresses from the fixed lists above exist.
     * A programming error must not silently turn into a broad MMIO read. */
    if(!display_mmio_allowed(address))for(;;)__asm__ volatile("wfe");
    uint32_t value=*(volatile const uint32_t *)address;
    __asm__ volatile("dmb sy":::"memory");
#ifdef STAGE0_DISPLAY_READPROBE
    display_readprobe_observe(address,value);
#endif
    return value;
}
static void word(struct output *o,uintptr_t address,uint32_t value) {
    hex(o,address,8);put(o,"=");hex(o,value,8);put(o," ");
}
#endif
static const uint8_t *handoff_fdt;
void display_snapshot_set_fdt(const uint8_t *fdt) {
    handoff_fdt=fdt;
#ifdef STAGE0_DISPLAY_READPROBE
    display_readprobe_set_fdt(fdt);
#endif
}
unsigned display_snapshot_log(uint8_t *log,unsigned cap) {
    const uint8_t *fdt=handoff_fdt;
    struct output o={log,0,cap};
    if(!log || cap<DISPLAY_LOG_CAP)return 0;
    put(&o,"display-snapshot-v1: phase=consumed-request-pre-xnu writes=0 dma-addresses=opaque\n");
#if !defined(__aarch64__) || defined(STAGE0_UFS_QEMU)
    (void)fdt;put(&o,"display-snapshot: skipped platform-no-physical-mmio\n");
#else
    uint64_t el,sctlr;__asm__ volatile("mrs %0,CurrentEL; mrs %1,sctlr_el1":"=r"(el),"=r"(sctlr));
    if(el!=4 || (sctlr&0x1005) || (uintptr_t)fdt!=0x47c80000u ||
       !display_profile_valid(fdt,0x100000u)) {
        put(&o,"display-snapshot: refused entry-or-fdt-profile; reads=0\n");return o.n;
    }
    uint32_t power[5];
    for(unsigned i=0;i<5;i++){power[i]=read_config(power_regs[i]);word(&o,power_regs[i],power[i]);}
    put(&o,"\n");unsigned sampled=0;
    for(unsigned side=0;side<2;side++) {
        uintptr_t config=0x14400000u+side*0x200000u;
        if(!display_power_on(power[0]) || !display_power_on(power[1+side]) || !display_power_on(power[3+side])) {
            put(&o,"display-domain: ");hex(&o,config,8);put(&o," skipped power-not-proven\n");continue;
        }
        uint32_t gates=read_config(config+0x100);word(&o,config+0x100,gates);put(&o,"\n");
        for(unsigned engine=0;engine<4;engine++) {
            uintptr_t base=engine_base(side*4+engine);
            if(!display_clock_on(gates,engine)) {
                put(&o,"display-engine: ");hex(&o,base,8);put(&o," skipped clock-gated\n");continue;
            }
            put(&o,"display-engine: ");hex(&o,base,8);put(&o," config-only\n");
            for(unsigned j=0;j<sizeof common_regs/sizeof *common_regs;j++) {
                uintptr_t a=base+common_regs[j];word(&o,a,read_config(a));
            }
            put(&o,"\n");
            for(unsigned l=0;l<2;l++) {
                for(unsigned j=0;j<sizeof layer_regs/sizeof *layer_regs;j++) {
                    uintptr_t a=base+layer_regs[j]+l*0x20u;word(&o,a,read_config(a));
                }
                put(&o,"\n");
            }
            sampled++;
        }
    }
    put(&o,"display-snapshot: sampled-engines=");hex(&o,sampled,2);
    put(&o," scanout-verified=0 physical-fb-verified=0\n");
#endif
    return o.n;
}
