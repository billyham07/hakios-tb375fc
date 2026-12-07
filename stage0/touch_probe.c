/* Touch bring-up step 1, read only: how LK leaves SPI2 (NT36532 TDDI touch) at the handoff.
 * Addresses: device FDT (spi2@11012000, pinctrl@10005000, pericfg_ao 0x11036000, topckgen 0x10000000)
 * and the MT6897 vendor clk/pinctrl drivers (clk-mt6897-peri.c perao0 CG bit14, clk-mt6897.c
 * CLK_CFG_18 spi2_sel [26:24] pdn 31, pinctrl-mt6897.c mode/dir/do/di). SPI2 registers are read
 * only when its clock is on (an ungated read can stall the bus). */
#include <stdint.h>
#define PERAO 0x11036000ul
#define TOPCK 0x10000000ul
#define GPIO 0x10005000ul
#define SPI2 0x11012000ul
static uint32_t rd32(uintptr_t p) { return *(volatile uint32_t *)p; }
uint32_t touch_probe_words[24];
unsigned touch_probe_count;
void touch_probe_read(void) {
#ifndef STAGE0_UFS_QEMU
    unsigned n=0;
    uint32_t cg=rd32(PERAO+0x10), cfg=rd32(TOPCK+0x130);
    touch_probe_words[n++]=cg;                    /* bit14 set = SPI2 bclk gated */
    touch_probe_words[n++]=cfg;                   /* [26:24] spi2_sel, bit31 pdn */
    touch_probe_words[n++]=rd32(GPIO+0x310);      /* mode pins 8-15 (9 int, 11-14 spi) */
    touch_probe_words[n++]=rd32(GPIO+0x370);      /* mode pins 56-63 (60 reset) */
    touch_probe_words[n++]=rd32(GPIO+0x000);      /* dir 0-31 */
    touch_probe_words[n++]=rd32(GPIO+0x010);      /* dir 32-63 */
    touch_probe_words[n++]=rd32(GPIO+0x100);      /* dout 0-31 */
    touch_probe_words[n++]=rd32(GPIO+0x110);      /* dout 32-63 */
    touch_probe_words[n++]=rd32(GPIO+0x200);      /* din 0-31 */
    touch_probe_words[n++]=rd32(GPIO+0x210);      /* din 32-63 */
    if(!(cg&(1u<<14)) && !(cfg&(1u<<31)))
        for(unsigned off=0;off<=0x2c;off+=4)touch_probe_words[n++]=rd32(SPI2+off);
    touch_probe_count=n;
#endif
}

/* Touch bring-up step 2: MTK SPI2 in FIFO mode (spi-mt65xx.c, mt6985 compat: ipm_design,
 * sw_cs, enhance_timing) and the NT36532 identification (UniXNU ShengNovatekTouch nvt_identify:
 * engine reset 0x7FFF80<-0x5A, bootloader reset 0x1FB43E<-0x69, 6-byte id at 0x1FB104). The
 * touch IC is held in reset by LK (GPIO60 out low); it is released first. Slow SCK on purpose. */
#define SPI_CFG1 0x04
#define SPI_TX 0x10
#define SPI_RX 0x14
#define SPI_CMD 0x18
#define SPI_ST0 0x1c
#define SPI_ST1 0x20
#define SPI_PAD 0x24
#define SPI_CFG2 0x28
#define CMD_ACT (1u<<0)
#define CMD_RST (1u<<2)
#define CMD_DEASSERT (1u<<5)
#define CMD_SAMPLE (1u<<6)
#define CMD_CSPOL (1u<<7)
#define CMD_CPHA (1u<<8)
#define CMD_CPOL (1u<<9)
#define CMD_RXDMA (1u<<10)
#define CMD_TXDMA (1u<<11)
#define CMD_TXMSB (1u<<12)
#define CMD_RXMSB (1u<<13)
#define CMD_RXEND (1u<<14)
#define CMD_TXEND (1u<<15)
#define CMD_IE (3u<<16)
#define CMD_CSPIN (1u<<18)
#define CMD_NONIDLE (1u<<19)
#define CMD_LOOP (1u<<21)
static void wr32(uintptr_t p,uint32_t v){*(volatile uint32_t *)p=v;__asm__ volatile("dsb sy":::"memory");}
static void delay_us(uint64_t us){uint64_t f,s,n;__asm__ volatile("mrs %0,cntfrq_el0":"=r"(f));__asm__ volatile("isb;mrs %0,cntpct_el0":"=r"(s));
    do __asm__ volatile("isb;mrs %0,cntpct_el0":"=r"(n)); while(n-s<f/1000000*us);}
uint32_t touch_spi_errors, touch_spi_xfers;
static void spi_cs(int on){
    uint32_t c=rd32(SPI2+SPI_CMD);
    if(on)wr32(SPI2+SPI_CMD,c|CMD_CSPOL);
    else{wr32(SPI2+SPI_CMD,c&~CMD_CSPOL);c=rd32(SPI2+SPI_CMD);wr32(SPI2+SPI_CMD,c|CMD_RST);wr32(SPI2+SPI_CMD,c&~CMD_RST);}
}
static void spi_init(void){
    uint32_t c=rd32(SPI2+SPI_CMD);
    c|=CMD_RST;wr32(SPI2+SPI_CMD,c);c&=~CMD_RST;
    c|=CMD_NONIDLE|CMD_CSPIN|CMD_TXMSB|CMD_RXMSB;
    c&=~(CMD_LOOP|CMD_CPHA|CMD_CPOL|CMD_TXEND|CMD_RXEND|CMD_CSPOL|CMD_SAMPLE|CMD_TXDMA|CMD_RXDMA|CMD_DEASSERT|CMD_IE);
    c=(c&~(7u<<22))|(3u<<22);                     /* FDT mediatek,tickdly = <3 ...> */
    wr32(SPI2+SPI_CMD,c);
    wr32(SPI2+SPI_PAD,0);                          /* FDT mediatek,pad-select = <0> */
    wr32(SPI2+SPI_CFG2,(49u<<16)|49u);             /* sck high/low = 50 ticks: ~2 MHz from 208 MHz */
}
/* Full duplex, CS held across 32-byte FIFO packets. 0 ok, -1 timeout. */
extern void wdt_kick(void);
static int spi_xfer(const uint8_t *tx,uint8_t *rx,unsigned len){
    /* Each transfer finishes or times out within ~0.1 s per packet: progress, not a hang, so keep
     * the watchdog off a long firmware download (devloop 20261107T174129Z: reset mid-download). */
    if(!(touch_spi_xfers++&15))wdt_kick();
    spi_cs(1);
    for(unsigned done=0;done<len;){
        unsigned n=len-done>32?32:len-done;
        uint32_t c1=rd32(SPI2+SPI_CFG1)&~(0xffff0000u|0xff00u);
        wr32(SPI2+SPI_CFG1,c1|((n-1)<<16));
        for(unsigned i=0;i<n;i+=4){uint32_t w=0;for(unsigned b=0;b<4&&i+b<n;b++)w|=(uint32_t)(tx?tx[done+i+b]:0)<<(8*b);wr32(SPI2+SPI_TX,w);}
        wr32(SPI2+SPI_CMD,rd32(SPI2+SPI_CMD)|CMD_ACT);
        uint64_t f,s,t;__asm__ volatile("mrs %0,cntfrq_el0":"=r"(f));__asm__ volatile("isb;mrs %0,cntpct_el0":"=r"(s));
        while(!rd32(SPI2+SPI_ST1)){__asm__ volatile("isb;mrs %0,cntpct_el0":"=r"(t));if(t-s>f/10){touch_spi_errors++;spi_cs(0);return -1;}}
        (void)rd32(SPI2+SPI_ST0);
        for(unsigned i=0;i<n;i+=4){uint32_t w=rd32(SPI2+SPI_RX);if(rx)for(unsigned b=0;b<4&&i+b<n;b++)rx[done+i+b]=(uint8_t)(w>>(8*b));}
        done+=n;
    }
    spi_cs(0);
    return 0;
}
/* Touch bring-up step 3: the NT36532 protocol is UniXNU ShengNovatekTouch NvtProtocol.c, compiled
 * unmodified (stage0/nvt/); this file supplies its bus (FIFO SPI above) and delay. The firmware
 * arrives as the XNU payload entry "touchfw" (/vendor/firmware/novatek_ts_fw_boe.bin). */
#include "nvt/NvtProtocol.h"
void *memcpy(void *d,const void *s2,size_t n){uint8_t *a=d;const uint8_t *b=s2;while(n--)*a++=*b++;return d;}
void *memset(void *d,int c,size_t n){uint8_t *a=d;while(n--)*a++=(uint8_t)c;return d;}
int memcmp(const void *x,const void *y,size_t n){const uint8_t *a=x,*b=y;for(;n;n--,a++,b++)if(*a!=*b)return *a-*b;return 0;}
static int bus_xfer(void *ctx,const uint8_t *tx,uint8_t *rx,size_t len){(void)ctx;return spi_xfer(tx,rx,(unsigned)len);}
static void bus_delay(void *ctx,unsigned ms){(void)ctx;delay_us((uint64_t)ms*1000);}
/* Filled at run time: stage0 runs relocated, so a static initializer would hold link-time function
 * addresses (the hang of devloop 20261107T174414Z/174716Z). */
static struct nvt_bus nbus;
static uint8_t nscratch[NVT_TRANSFER_LEN+8],nrx[NVT_READ_MAX+2];
static struct nvt_chip chip;
static struct nvt_fw fw;
const uint8_t *touch_fw_data; uint32_t touch_fw_size;   /* set by xnu_boot_run from the payload */
uint8_t touch_id[6], touch_casc; int touch_id_rc=-99, touch_parse_rc=-99, touch_dl_rc=-99, touch_info_rc=-99;
unsigned touch_id_tries, touch_dl_attempt, touch_dl_stage, touch_dl_polls, touch_fw_parts;
uint32_t touch_event_buf(void){return chip.map?chip.map->event_buf:0;}
uint8_t touch_reset_state[5], touch_fw_ver, touch_fw_type, touch_xnum, touch_ynum, touch_wait;
uint16_t touch_xmax, touch_ymax, touch_pid; uint64_t touch_dl_us;
#define TOUCH_KEEP 12
#define TOUCH_FRAMES 120
uint32_t touch_frames; uint8_t touch_frame[TOUCH_FRAMES][8]; uint32_t touch_frame_ms[TOUCH_FRAMES];
uint32_t touch_irqs, touch_samples, touch_read_errors; uint8_t touch_raw[TOUCH_KEEP][6], touch_first[2][16];
void touch_identify(void){
#ifndef STAGE0_UFS_QEMU
#if defined(STAGE0_TOUCH_STEPS) && STAGE0_TOUCH_STEPS == 0
    return;
#endif
    wr32(GPIO+0x114,1u<<28);                       /* GPIO60 (TP reset) high: dout set register */
    delay_us(20000);
    spi_init();
    nbus.ctx=0;nbus.xfer=bus_xfer;nbus.delay_ms=bus_delay;
    chip.bus=&nbus;chip.scratch=nscratch;chip.rxbuf=nrx;
    touch_id_rc=nvt_identify(&chip);
    for(unsigned i=0;i<6;i++)touch_id[i]=chip.id[i];
    touch_casc=(uint8_t)chip.cascade;
    if(touch_id_rc)return;
    if(!touch_fw_data){touch_parse_rc=-1;return;}
    touch_parse_rc=nvt_fw_parse(&fw,touch_fw_data,touch_fw_size);
    touch_fw_parts=fw.count;
    if(touch_parse_rc)return;
#if defined(STAGE0_TOUCH_STEPS) && STAGE0_TOUCH_STEPS < 3
    return;   /* bisecting a hang (devloop 20261107T174414Z) */
#endif
    uint64_t f,a,b;__asm__ volatile("mrs %0,cntfrq_el0":"=r"(f));__asm__ volatile("isb;mrs %0,cntpct_el0":"=r"(a));
    touch_dl_rc=nvt_download_firmware(&chip,&fw);
    __asm__ volatile("isb;mrs %0,cntpct_el0":"=r"(b));touch_dl_us=(b-a)*1000000/f;
    touch_dl_attempt=chip.dl_attempt;touch_dl_stage=chip.dl_stage;touch_dl_polls=chip.dl_polls;touch_wait=chip.dl_wait_value;
    for(unsigned i=0;i<5;i++)touch_reset_state[i]=chip.dl_reset_state[i];
    if(touch_dl_rc)return;
    struct nvt_fw_info info;
    touch_info_rc=nvt_get_fw_info(&chip,&info);
    touch_fw_ver=info.fw_ver;touch_fw_type=info.fw_type;touch_xnum=info.x_num;touch_ynum=info.y_num;
    touch_xmax=info.abs_x_max;touch_ymax=info.abs_y_max;touch_pid=info.pid;
    /* Step 4: touches. The firmware pulls GPIO9 low when it has an event (irq-gpio, falling edge);
     * read 64 bytes of the event buffer then, as nt36xxx nvt_ts_work_func does. Records start
     * with (id<<3)|status (1 down, 2 move); keep raw bytes, decode on the host. 20 s window. */
#ifdef STAGE0_TOUCH_NOPOLL
    (void)f; return;   /* --touch: bring-up only; XNU's driver reads the events (tb375fc-touch handoff) */
#endif
    uint64_t t0,now;__asm__ volatile("isb;mrs %0,cntpct_el0":"=r"(t0));
    uint8_t ev[64];
    do {
        __asm__ volatile("isb;mrs %0,cntpct_el0":"=r"(now));
        if(!(rd32(GPIO+0x200)&(1u<<9))) {
            touch_irqs++;
            if(nvt_read(&chip,chip.map->event_buf,ev,sizeof ev)){touch_read_errors++;continue;}
            for(unsigned i=0;i<10;i++){
                uint8_t st=ev[i*6]&7,id=ev[i*6]>>3;
                if((st==1||st==2)&&id&&id<=10){
                    if(touch_samples<TOUCH_KEEP)for(unsigned b=0;b<6;b++)touch_raw[touch_samples][b]=ev[i*6+b];
                    else for(unsigned b=0;b<6;b++)touch_raw[TOUCH_KEEP-1][b]=ev[i*6+b];   /* last one */
                    touch_samples++;
                }
            }
            if(touch_irqs<=2)for(unsigned b=0;b<16;b++)touch_first[touch_irqs-1][b]=ev[b];
            /* every frame that differs from the previous one in its first 8 bytes (slide evidence) */
            {int same=touch_frames>0;
             for(unsigned b=0;b<8&&same;b++)if(touch_frame[(touch_frames-1)%TOUCH_FRAMES][b]!=ev[b])same=0;
             if(!same && touch_frames<TOUCH_FRAMES){for(unsigned b=0;b<8;b++)touch_frame[touch_frames][b]=ev[b];
                 touch_frame_ms[touch_frames]=(uint32_t)((now-t0)*1000/f);touch_frames++;}}
            delay_us(2000);
        }
        if(!(touch_irqs&63))wdt_kick();
        wdt_kick();
    } while(now-t0<f*20);
#endif
}
