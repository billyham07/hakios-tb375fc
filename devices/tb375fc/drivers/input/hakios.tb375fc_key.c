/* TB375FC M2b, one polling event channel, not a complete HID service.
 * Register layout/readw polarity: MTK mtk-kpd.c. Wiring: exact TB375FC FDT.
 * Debounce model inspired by HakiOS mtk@3f31f34 redwood_mtkkeys.c.
 * No foreign PMIC, clock, pinctrl, cpufreq, or controller writes.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/uio.h>
#include <miscfs/devfs/devfs.h>
#include <kern/locks.h>
#include <kern/clock.h>
#include <pexpert/device_tree.h>
#include <libkern/libkern.h>
#include "tb375fc_key.h"
extern vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
static vm_offset_t kp;
static int ready, pending;
static struct tb_key_filter filter;
static struct tb_key_event event;
static LCK_GRP_DECLARE(key_grp,"tb375fc-key");
static LCK_MTX_DECLARE(key_lock,&key_grp);
static uint16_t rd(unsigned off) { return *(volatile uint16_t *)(kp+off); }
static int key_open(dev_t d,int f,__unused int t,__unused proc_t p) {
    if(minor(d)||!ready)return ENXIO;
    return f&FWRITE ? EROFS : 0;
}
static int key_close(__unused dev_t d,__unused int f,__unused int t,__unused proc_t p) { return 0; }
static int key_read(dev_t d,struct uio *u,__unused int f) {
    int error=0;
    if(minor(d)||!ready)return ENXIO;
    if(uio_resid(u)!=sizeof(event))return EINVAL;
    lck_mtx_lock(&key_lock);
    if(!pending) {
        uint16_t mem[5]; uint64_t now,ns;
        for(unsigned i=0;i<5;i++)mem[i]=rd(4+4*i);
        /* Only mapped bits count, as mtk-kpd.c skips hw_init_map[i]==0. Pressing volume-down
         * also clears the unmapped 9-stride bits 9,18,...,63 (mem=fdfe f7fb dfef 7fbf 00ff,
         * devloop 20261107T151629Z); FDT hw-init-map maps only bit0 (0x72) and bit1 (0xf9). */
        if(rd(0x24)!=1) {
            static int told;
            if(told++<8)printf("tb375fc-key: EIO mem=%04x %04x %04x %04x %04x en=%04x\n",
                mem[0],mem[1],mem[2],mem[3],mem[4],rd(0x24));
            error=EIO; goto done;
        }
        clock_get_uptime(&now); absolutetime_to_nanoseconds(now,&ns);
        pending=tb_key_sample(&filter,mem[0],ns/1000000,&event);
    }
    if(!pending) { error=EWOULDBLOCK; goto done; }
    error=uiomove((caddr_t)&event,sizeof(event),u);
    if(!error) {
        printf("tb375fc-key: event seq=%u page=12 usage=234 down=%u raw=0x%04x\n",
               event.sequence,event.down,event.raw);
        pending=0; /* retain on EFAULT; never silently lose a transition */
    }
 done:
    lck_mtx_unlock(&key_lock);
    return error;
}
static int key_write(__unused dev_t d,__unused struct uio *u,__unused int f) { return EROFS; }
static int key_ioctl(__unused dev_t d,__unused u_long c,__unused caddr_t a,
                     __unused int f,__unused proc_t p) { return ENOTTY; }
static const struct cdevsw key_cdev={
    .d_open=key_open,.d_close=key_close,.d_read=key_read,.d_write=key_write,
    .d_ioctl=key_ioctl,.d_stop=eno_stop,.d_reset=eno_reset,.d_ttys=NULL,
    .d_select=eno_select,.d_mmap=eno_mmap,.d_strategy=eno_strat,
    .d_reserved_1=eno_getc,.d_reserved_2=eno_putc,.d_type=D_TTY,
};
void tb375fc_key_init(void);
void tb375fc_key_init(void) {
    DTEntry chosen,armio;
    const void *raw,*kind; unsigned bytes,kbytes; uint64_t h[4];
    if(SecureDTLookupEntry(NULL,"/chosen",&chosen)!=kSuccess ||
       SecureDTGetProperty(chosen,"tb375fc-key",&raw,&bytes)!=kSuccess)return;
    if(bytes!=sizeof(h))goto bad;
    bcopy(raw,h,sizeof(h));
    if(SecureDTLookupEntry(NULL,"/arm-io",&armio)!=kSuccess ||
       SecureDTGetProperty(armio,"device_type",&kind,&kbytes)!=kSuccess ||
       kbytes!=7 || memcmp(kind,"mt6897",7) ||
       h[0]!=1 || h[1]!=TB_KEY_PHYS || h[2]!=0x1000 || h[3]!=TB_KEY_INTID)goto bad;
    kp=ml_io_map(TB_KEY_PHYS,0x1000);
    if(!kp || rd(0x24)!=1 || rd(4)!=0xffff)goto bad;
    int major=cdevsw_add(-1,&key_cdev);
    if(major<0)goto bad;
    if(!devfs_make_node(makedev(major,0),DEVFS_CHAR,UID_ROOT,GID_OPERATOR,0400,"tbkey0")) {
        cdevsw_remove(major,&key_cdev); goto bad;
    }
    ready=1;
    printf("tb375fc-key: published /dev/tbkey0 volume-down bit=0 debounce-ms=20 writes=0 irq-enable=0\n");
    return;
 bad:
    printf("tb375fc-key: init refused\n");
}
