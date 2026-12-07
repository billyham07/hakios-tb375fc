/* TB375FC: keep stage0's TOPRGU watchdog (stage0/wdt.c, 0x1c00a000, armed <= 31 s) from firing
 * while XNU is healthy, so a run can last longer than the watchdog length. A kernel thread writes
 * the RESTART key every 5 s; if the scheduler stops, the watchdog still resets the SoC back to
 * LOS as before. Register and key: Linux drivers/watchdog/mtk_wdt.c (WDT_SWRST is not touched).
 * Mode and length are left as stage0 armed them; stage0 restores LK's values on the way back.
 * Boot-arg tbwdt=0: no petting (the old behaviour).
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <kern/thread.h>
#ifndef MAXPRI_KERNEL
#define MAXPRI_KERNEL 95   /* osfmk/kern/sched.h, not exported to bsd/ */
#endif
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <libkern/libkern.h>

extern vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern void IOSleep(unsigned int milliseconds);
extern kern_return_t kernel_thread_start_priority(thread_continue_t, void *, integer_t, thread_t *);
extern void thread_deallocate(thread_t);

#define WDT_PHYS     0x1c00a000u
#define WDT_MODE     0x00
#define WDT_RESTART  0x08
#define RESTART_KEY  0x1971u

static vm_offset_t wdt;
static uint32_t tb_resident;
static volatile int tb_stopping, tb_usb_stop, tb_stop_pet;
volatile int tb_display_awake = 1;
volatile int tb_lpm_quiet = 0;
static volatile int mic_active;
static volatile int k_hold;   /* shared AP SWINF2 SPMI lock (keys, wifi, mic, rtc) */
static void (*tb_awake_hook)(int awake);
extern void loader_return_early(const char *why);
#include "tb375fc_usb_probe.h"    /* devices/tb375fc/drivers/usb: read-only SSUSB state probe (tbusb=) */
#include "tb375fc_batt.h"        /* devices/tb375fc/drivers/power: MM8013 gauge over i2c-7, read-only (tbbatt=) */
#include "tb375fc_backlight.h"   /* dual SGM37604A brightness and display power (tbbl=) */
#include "tb375fc_rtc.h"         /* boot-only MT6685 UTC before any SWINF2 workers */
#include "tb375fc_amp.h"         /* AW883xx speaker amplifiers on i2c6 (tbamp=) */
#include "tb375fc_keys.h"        /* devices/tb375fc/drivers/input: power / volume keys -> /dev/hakios-touch (tbkeys=) */
#include "tb375fc_probe.h"       /* devices/tb375fc/drivers/probe: read-only hardware survey (tbprobe=) */
#include "tb375fc_wifi.h"      /* devices/tb375fc/drivers/wifi: Wi-Fi stage 1 power-on / chip ID / power-down (tbwifi=) */
#include "tb375fc_therm.h"     /* devices/tb375fc/drivers/thermal: thermal guard, emergency early return (tbtherm=) */
#include "tb375fc_dvfs.h"      /* devices/tb375fc/drivers/cpufreq: stepwise CPU clocks with throttle, LK steps back before the return (tbdvfs=) */
#include "tb375fc_cpuacct.h"   /* devices/tb375fc/drivers/cpufreq: per-thread CPU accounting on the USB live log (tbcpuacct=) */
#include "tb375fc_gpu.h"       /* devices/tb375fc/drivers/gpu: idle GPU rails off, LK values back before the return (tbgpu=) */
#include "tb375fc_dvfsrc.h"    /* devices/tb375fc/drivers/memory: DVFSRC level readout and SW_REQ DRAM floor over sysctl */
#include "tb375fc_lpm.h"       /* devices/tb375fc/drivers/power: MT6897 EL3 LPM/SPM/PMIC/UFS diagnostics */
#include "tb375fc_scp.h"       /* devices/tb375fc/drivers/sensor: MT6897 SCP SensorHub + orientation (tbscp=) */
#include "tb375fc_mic.h"       /* devices/tb375fc/drivers/audio: MT6368 AIN0 + AFE VUL0 /dev/hakios-mic (tbmic=) */
#include "tb375fc_bt.h"        /* devices/tb375fc/drivers/bt: MT6897 CONNSYS BGFSYS + BEIF H4 (tbbt=) */
#include "tb375fc_hid.h"       /* devices/tb375fc/drivers/bt: IOHIDResource + /dev/hakios-hid for BT HID */
#include "tb375fc_cam.h"       /* devices/tb375fc/drivers/camera: OV13B10/SC820CS power + Chip-ID probe */
#include "tb375fc_vcp.h"       /* devices/tb375fc/drivers/video: MT6897 VCP RISC-V video coprocessor */
static uint32_t pets;

/* Called on the loader's orderly-return thread, before unmount and CPU shutdown.
 * Stop each owner's loop; never restore registers while that owner can still write them. */
extern int tb375fc_touch_stop(void) __attribute__((weak));
extern void tb375fc_scanout_stop(void) __attribute__((weak));
extern void tb375fc_ufs_hibern8_restore(void) __attribute__((weak));
void tb375fc_prepare_return(void);
void
tb375fc_prepare_return(void)
{
    /* Shut down BGFSYS while Wi-Fi CONNSYS is still powered on (before tb_stopping). */
    tbbt_stop_for_return();
    tb_stopping = 1;
    tbmic_stop_for_return();
    tbvcp_stop_for_return();
    tbcam_stop_for_return();
    if (tb_awake_hook) tb_awake_hook(1);
    for (int i = 0; i < 100 && lpm_worker; i++) IOSleep(10);
    (void)psci_deep_idle_set(0, 0, 0);
    tb375fc_dvfsrc_set_sleep(0);
    tb375fc_lpm_restore();
    if (tb375fc_ufs_hibern8_restore) tb375fc_ufs_hibern8_restore();
    if (tb375fc_scanout_stop) tb375fc_scanout_stop();
    c_emerg = 1;
    d_stop = 1;
    tbcpuacct_stop();
    if (tb375fc_touch_stop && tb375fc_touch_stop()) {
        printf("tb375fc: touch shutdown timeout; watchdog reset\n");
        tb_stop_pet = 1;
        for (;;) IOSleep(1000);
    }
    uint64_t end = b_uptime_ms() + 60000, last_log = b_uptime_ms();
    while (b_worker || k_worker || w_worker || d_worker || gpu_worker || bl_worker || acct_worker || a_worker || scp_worker || bt_worker) {
        uint64_t now = b_uptime_ms();
        if (now - last_log >= 2000) {
            printf("tb375fc: return waiting batt=%d keys=%d wifi=%d dvfs=%d gpu=%d bl=%d acct=%d audio=%d scp=%d bt=%d\n",
                b_worker, k_worker, w_worker, d_worker, gpu_worker, bl_worker, acct_worker, a_worker, scp_worker, bt_worker);
            last_log = now;
        }
        if (now >= end) {
            printf("tb375fc: shutdown timeout batt=%d keys=%d wifi=%d usb=%d dvfs=%d gpu=%d bl=%d acct=%d audio=%d scp=%d bt=%d; watchdog reset\n",
                b_worker, k_worker, w_worker, u_worker, d_worker, gpu_worker, bl_worker, acct_worker, a_worker, scp_worker, bt_worker);
            tb_stop_pet = 1;
            for (;;) IOSleep(1000);
        }
        IOSleep(50);
    }
    printf("tb375fc: non-usb workers stopped; restoring dvfsrc (keeping usb for var_save)\n");
    tb375fc_dvfsrc_restore();
}

void tb375fc_stop_usb_now(void);
void
tb375fc_stop_usb_now(void)
{
    printf("tb375fc: var_save done; stopping usb before loader_return\n");
    IOSleep(150);
    tb_usb_stop = 1;
    uint64_t uend = b_uptime_ms() + 10000;
    while (u_worker) {
        if (b_uptime_ms() >= uend) break;
        IOSleep(50);
    }
    printf("tb375fc: drivers stopped; LK hardware state restored\n");
}

static volatile int tb_sleep_usb_return;

static void
wdt_thread(__unused void *param, __unused wait_result_t wr)
{
    for (;;) {
        uint64_t now_ms = b_uptime_ms();
        if (tb_sleep_usb_return && !tb_stopping) {
            tb_sleep_usb_return = 0;
            loader_return_early("USB host requested LOS during sleep");
        }
        if (tb_resident && !tb_stopping && u_worker && g_health_ms && now_ms > g_health_ms && now_ms - g_health_ms > 30000) {
            printf("tb375fc-wdt: USB poll worker stalled; watchdog reset\n");
            tb_stop_pet = 1;
        }
        if (tb_stop_pet) { IOSleep(1000); continue; }
        *(volatile uint32_t *)(wdt + WDT_RESTART) = RESTART_KEY;
        __asm__ volatile("dsb sy" ::: "memory");
        if (!(pets++ % 12))
            printf("tb375fc-wdt: pet %u mode=0x%x\n", pets, *(volatile uint32_t *)(wdt + WDT_MODE));
        IOSleep(5000);
    }
}

/* Hooks called from osfmk/arm64/psci_smp.c psci_smp_sleep_boot_cpu() (syssleep=1) */
bool tb375fc_sleep_alive(bool feed);
bool
tb375fc_sleep_alive(bool feed)
{
    if (feed && wdt && !tb_stop_pet) {
        *(volatile uint32_t *)(wdt + WDT_RESTART) = RESTART_KEY;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    bool want_ret = false;
    if (u_worker && tb375fc_usb_sleep_poll(&want_ret)) {
        if (want_ret) tb_sleep_usb_return = 1;
        return true;
    }
    return tb_stopping != 0;
}

bool tb375fc_sleep_power_down(void);
bool
tb375fc_sleep_power_down(void)
{
    if (!k_pmif || k_hold) return false;
    uint8_t top = 0xff;
    if (k_spmi_read(0x1e, &top) != 0) return false;
    return (top & (1u << 1)) == 0; /* MT6363 TOPSTATUS bit 1 PWRKEY_DEB active-low */
}

void tb375fc_sleep_woke(void);
void
tb375fc_sleep_woke(void)
{
    if (wdt && !tb_stop_pet) {
        *(volatile uint32_t *)(wdt + WDT_RESTART) = RESTART_KEY;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    g_health_ms = 0; /* reset until USB worker runs after timebase rewind */
}

void tb375fc_wdt_init(void);
void
tb375fc_wdt_init(void)
{
    DTEntry armio;
    const void *kind;
    unsigned bytes;
    uint32_t on = 1;
    thread_t thread;

    PE_parse_boot_argn("tbwdt", &on, sizeof(on));
    if (!on) {
        printf("tb375fc-wdt: tbwdt=0, not petting\n");
        return;
    }
    if (SecureDTLookupEntry(NULL, "/arm-io", &armio) != kSuccess ||
        SecureDTGetProperty(armio, "device_type", &kind, &bytes) != kSuccess ||
        bytes != 7 || memcmp(kind, "mt6897", 7)) {
        return;
    }
    wdt = ml_io_map(WDT_PHYS, 0x1000);
    if (!wdt) {
        printf("tb375fc-wdt: map refused\n");
        return;
    }
    /* Enabled (bit 0) by stage0 --wdt; with it off there is nothing to keep alive. */
    if (!(*(volatile uint32_t *)(wdt + WDT_MODE) & 1)) {
        printf("tb375fc-wdt: watchdog not armed (mode=0x%x), not petting\n", *(volatile uint32_t *)(wdt + WDT_MODE));
        return;
    }
    /* Highest kernel priority: a busy userland (the window server drawing on 8 cores) must not starve
     * it past the watchdog length; a scheduler hang stops petting, and the USB worker has its own health check. */
    if (kernel_thread_start_priority(wdt_thread, NULL, MAXPRI_KERNEL, &thread) != KERN_SUCCESS) {
        printf("tb375fc-wdt: thread refused\n");
        return;
    }
    thread_deallocate(thread);
    PE_parse_boot_argn("tbresident", &tb_resident, sizeof(tb_resident));
    printf("tb375fc: resident=%u (USB return and watchdog active)\n", tb_resident);
    tbrtc_start();
    tb375fc_dvfsrc_boot_log();
    tbusb_start();
    tbbatt_start();
    tbbl_start();
    tbamp_start();
    tbkeys_start();
    tbprobe_start();
    tbwifi_start();
    tbtherm_start();
    tbgpu_start();
    tbdvfs_start();
    tbcpuacct_start();
    tblpm_start();
    tbscp_start();
    tbmic_start();
    tbbt_start();
    tbhid_start();
    tbcam_start();
    tbvcp_dev_start();
    printf("tb375fc-wdt: petting TOPRGU every 5 s\n");
}
