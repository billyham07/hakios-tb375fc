/*
 * TB375FC: /dev/hakios-hid — HID devices created via IOHIDResource / IOHIDUserDevice
 * (bluetoothd for Bluetooth keyboards, mice, and game controllers) forwarded to backboardd.
 *
 * Reference: work/references/hakios-xnu-mtk-new (commit e069a56c, kernel/overlay/bsd/dev/hakios_hid.c).
 */
#ifndef TB375FC_HID_H
#define TB375FC_HID_H

#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/kalloc.h>
#include <libkern/libkern.h>
#include <miscfs/devfs/devfs.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>

#define HAKIOS_HID_ADD          1u
#define HAKIOS_HID_REPORT       2u
#define HAKIOS_HID_REMOVE       3u

struct hakios_hid_record {
    uint32_t type;
    uint32_t device;
    uint32_t length;
    uint32_t reserved;
    uint64_t time;
};

#define TBHID_QUEUE             256u
#define TBHID_DEVICES           8u

struct tbhid_rec {
    uint32_t size;
    struct hakios_hid_record r;
};

static lck_grp_t *tbhid_lck_grp;
static lck_mtx_t *tbhid_lock;

static struct tbhid_rec *tbhid_queue[TBHID_QUEUE];
static unsigned tbhid_head, tbhid_tail;
static uint32_t tbhid_dropped, tbhid_adds, tbhid_reports, tbhid_ready;
static bool tbhid_reading;

static struct {
    uint32_t id, length;
    uint8_t *properties;
} tbhid_devices[TBHID_DEVICES];

extern void tb375fc_hid_io_start(void);

static struct tbhid_rec *
tbhid_record_make(uint32_t type, uint32_t device, uint64_t time, const void *data, uint32_t length)
{
    uint32_t padded = (length + 7u) & ~7u;
    uint32_t size = (uint32_t)sizeof(struct tbhid_rec) + padded;
    struct tbhid_rec *r = kalloc_data(size, Z_WAITOK | Z_ZERO);

    if (r != NULL) {
        r->size = size;
        r->r.type = type;
        r->r.device = device;
        r->r.length = length;
        r->r.time = time;
        if (length != 0 && data != NULL) {
            memcpy(r + 1, data, length);
        }
    }
    return r;
}

static void
tbhid_record_free(struct tbhid_rec *r)
{
    kfree_data(r, r->size);
}

static void
tbhid_queue_put_locked(struct tbhid_rec *r)
{
    if (tbhid_tail - tbhid_head == TBHID_QUEUE) {
        if (r->r.type == HAKIOS_HID_REPORT) {
            tbhid_dropped++;
            tbhid_record_free(r);
            return;
        }
        tbhid_record_free(tbhid_queue[tbhid_head++ % TBHID_QUEUE]);
        tbhid_dropped++;
    }
    tbhid_queue[tbhid_tail++ % TBHID_QUEUE] = r;
}

static void
tbhid_queue_flush_locked(void)
{
    while (tbhid_head != tbhid_tail) {
        tbhid_record_free(tbhid_queue[tbhid_head++ % TBHID_QUEUE]);
    }
}

void
hakios_hid_post(uint32_t type, uint32_t device, uint64_t time, const void *data, uint32_t length)
{
    struct tbhid_rec *r = tbhid_record_make(type, device, time, data, length);
    uint8_t *kept = NULL;

    if (type == HAKIOS_HID_ADD && length != 0 && data != NULL &&
        (kept = kalloc_data(length, Z_WAITOK)) != NULL) {
        memcpy(kept, data, length);
    }
    lck_mtx_lock(tbhid_lock);
    if (type == HAKIOS_HID_ADD) {
        unsigned i = 0;
        tbhid_adds++;
        while (i < TBHID_DEVICES && tbhid_devices[i].id != 0) {
            i++;
        }
        if (i < TBHID_DEVICES && kept != NULL) {
            tbhid_devices[i].id = device;
            tbhid_devices[i].length = length;
            tbhid_devices[i].properties = kept;
            kept = NULL;
        }
    } else if (type == HAKIOS_HID_REPORT) {
        tbhid_reports++;
    } else if (type == HAKIOS_HID_REMOVE) {
        for (unsigned i = 0; i < TBHID_DEVICES; i++) {
            if (tbhid_devices[i].id == device) {
                kfree_data(tbhid_devices[i].properties, tbhid_devices[i].length);
                tbhid_devices[i].id = 0;
                tbhid_devices[i].properties = NULL;
            }
        }
    }
    if (r != NULL && tbhid_reading) {
        tbhid_queue_put_locked(r);
        r = NULL;
    }
    lck_mtx_unlock(tbhid_lock);
    if (kept != NULL) {
        kfree_data(kept, length);
    }
    if (r != NULL) {
        tbhid_record_free(r);
    }
    wakeup(tbhid_queue);
}

static int
tbhid_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
    lck_mtx_lock(tbhid_lock);
    tbhid_queue_flush_locked();
    for (unsigned i = 0; i < TBHID_DEVICES; i++) {
        if (tbhid_devices[i].id == 0) continue;
        struct tbhid_rec *r = tbhid_record_make(HAKIOS_HID_ADD, tbhid_devices[i].id,
            mach_absolute_time(), tbhid_devices[i].properties, tbhid_devices[i].length);
        if (r != NULL) tbhid_queue_put_locked(r);
    }
    tbhid_reading = true;
    lck_mtx_unlock(tbhid_lock);
    return 0;
}

static int
tbhid_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
    lck_mtx_lock(tbhid_lock);
    tbhid_reading = false;
    tbhid_queue_flush_locked();
    lck_mtx_unlock(tbhid_lock);
    return 0;
}

static int
tbhid_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
    int error = 0, moved = 0;

    lck_mtx_lock(tbhid_lock);
    while (tbhid_head == tbhid_tail) {
        error = msleep(tbhid_queue, tbhid_lock, PZERO | PCATCH, "hakios-hid", NULL);
        if (error) {
            lck_mtx_unlock(tbhid_lock);
            return error;
        }
    }
    while (tbhid_head != tbhid_tail) {
        struct tbhid_rec *r = tbhid_queue[tbhid_head % TBHID_QUEUE];
        user_ssize_t want = (user_ssize_t)(r->size - offsetof(struct tbhid_rec, r));
        if (uio_resid(uio) < want) {
            if (moved == 0) error = EMSGSIZE;
            break;
        }
        tbhid_head++;
        lck_mtx_unlock(tbhid_lock);
        error = uiomove((caddr_t)&r->r, (int)want, uio);
        tbhid_record_free(r);
        lck_mtx_lock(tbhid_lock);
        if (error) break;
        moved++;
    }
    lck_mtx_unlock(tbhid_lock);
    return moved ? 0 : error;
}

static const struct cdevsw tbhid_cdevsw = {
    .d_open = tbhid_open, .d_close = tbhid_close, .d_read = tbhid_read, .d_write = eno_rdwrt,
    .d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
    .d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static int
tbhid_status_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char buf[160];
    unsigned active = 0;
    lck_mtx_lock(tbhid_lock);
    for (unsigned i = 0; i < TBHID_DEVICES; i++) {
        if (tbhid_devices[i].id != 0) active++;
    }
    snprintf(buf, sizeof(buf), "ready=%u reading=%d devs=%u adds=%u reports=%u dropped=%u",
        tbhid_ready, tbhid_reading ? 1 : 0, active, tbhid_adds, tbhid_reports, tbhid_dropped);
    lck_mtx_unlock(tbhid_lock);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, tbhid_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbhid_status_sysctl, "A", "TB375FC IOHIDResource / /dev/hakios-hid status");

static int
tbhid_ulog_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char line[256];
    if (!req->newptr) return 0;
    size_t len = req->newlen;
    if (len >= sizeof(line)) len = sizeof(line) - 1;
    int err = SYSCTL_IN(req, line, len);
    if (err) return err;
    line[len] = 0;
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
    if (len > 0) printf("tb375fc-hid: user: %s\n", line);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbhid_ulog, CTLTYPE_STRING | CTLFLAG_WR | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
    NULL, 0, tbhid_ulog_sysctl, "A", "TB375FC HID userland log sink");

static void
tbhid_start(void)
{
    tbhid_lck_grp = lck_grp_alloc_init("tb375fc-hid", LCK_GRP_ATTR_NULL);
    tbhid_lock = lck_mtx_alloc_init(tbhid_lck_grp, LCK_ATTR_NULL);
    int major = cdevsw_add(-1, &tbhid_cdevsw);
    if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, 501, 501, 0600, "hakios-hid") == NULL) {
        printf("tb375fc-hid: failed to create /dev/hakios-hid\n");
        return;
    }
    tbhid_ready = 1;
    tb375fc_hid_io_start();
}

#endif /* TB375FC_HID_H */
