#!/usr/bin/env python3
"""Capture the live XNU msgbuf stream of a TB375FC iPadOS run (kernel tbusb>=6) over USB.
  tb375fc-usb-logcap.py OUTFILE [--seconds N]
Waits for the vendor-class device 1209:0001 "TB375FC iPadOS", reads bulk EP 0x82 into OUTFILE until the device
disconnects (or N seconds pass), then writes OUTFILE.json (bytes, lines, first/last kernel timestamp, device status).
User space only: usbfs ioctls on /dev/bus/usb; no kernel driver binds to the device and no network interface is
created. Used by bin/devloop.py (usb-stream.log in the round directory)."""
import argparse, ctypes, errno, json, os, re, signal, sys, time
ap = argparse.ArgumentParser(); ap.add_argument('out'); ap.add_argument('--seconds', type=float, default=600)
a = ap.parse_args()
if a.seconds < 0: ap.error('--seconds must be nonnegative (0 = no deadline)')
libc = ctypes.CDLL(None, use_errno=True)
class Bulk(ctypes.Structure):
    _fields_ = [('ep', ctypes.c_uint), ('len', ctypes.c_uint), ('timeout', ctypes.c_uint), ('data', ctypes.c_void_p)]
class Ctrl(ctypes.Structure):
    _fields_ = [('bRequestType', ctypes.c_uint8), ('bRequest', ctypes.c_uint8), ('wValue', ctypes.c_uint16),
                ('wIndex', ctypes.c_uint16), ('wLength', ctypes.c_uint16), ('timeout', ctypes.c_uint), ('data', ctypes.c_void_p)]
def ioctl(fd, req, arg):
    if libc.ioctl(fd, ctypes.c_ulong(req), arg) < 0:
        e = ctypes.get_errno(); raise OSError(e, os.strerror(e))
def status(fd, rq):
    buf = ctypes.create_string_buffer(400)
    c = Ctrl(0xC0, rq, 0, 0, 400, 1000, ctypes.cast(buf, ctypes.c_void_p))
    n = libc.ioctl(fd, ctypes.c_ulong(0xC0185500), ctypes.byref(c))
    return buf.raw[:n].decode(errors='replace') if n > 0 else None
def find():
    base = '/sys/bus/usb/devices'
    for d in os.listdir(base):
        try:
            if open(f'{base}/{d}/idVendor').read().strip() == '1209' and open(f'{base}/{d}/idProduct').read().strip() == '0001':
                return int(open(f'{base}/{d}/busnum').read()), int(open(f'{base}/{d}/devnum').read())
        except OSError:
            pass
stop = [False]; signal.signal(signal.SIGTERM, lambda *_: stop.__setitem__(0, True))
t0 = time.time(); res = {'bytes': 0, 'appeared': None, 'ended': None}
out = open(a.out, 'wb')
def done():
    out.close()
    text = open(a.out, 'rb').read().decode(errors='replace')
    ts = re.findall(r'^\[ *([0-9]+\.[0-9]+)\]', text, re.M)
    res.update(lines=text.count('\n'), first_ts=ts[0] if ts else None, last_ts=ts[-1] if ts else None)
    json.dump(res, open(a.out + '.json', 'w'), indent=1); sys.exit(0)
f = None
while not stop[0] and (a.seconds == 0 or time.time() - t0 < a.seconds):
    f = find()
    if f: break
    time.sleep(0.2)
if not f:
    res['ended'] = 'device never appeared'; done()
res['appeared'] = round(time.time() - t0, 1); res['device'] = '%03d/%03d' % f
time.sleep(0.3)
try:
    fd = os.open('/dev/bus/usb/%03d/%03d' % f, os.O_RDWR)
    ioctl(fd, 0x8004550F, ctypes.byref(ctypes.c_uint(0)))
    res['status_open'] = status(fd, 0xF0)
except OSError as e:
    res['ended'] = 'open: %s' % e; done()
buf = ctypes.create_string_buffer(16384); last_stat = time.time()
while not stop[0] and (a.seconds == 0 or time.time() - t0 < a.seconds):
    b = Bulk(0x82, 16384, 500, ctypes.cast(buf, ctypes.c_void_p))
    n = libc.ioctl(fd, ctypes.c_ulong(0xC0185502), ctypes.byref(b))
    if n > 0:
        out.write(buf.raw[:n]); out.flush(); res['bytes'] += n
    elif n < 0:
        e = ctypes.get_errno()
        if e == errno.ETIMEDOUT: continue
        res['ended'] = 'device gone after %.1f s (%s)' % (time.time() - t0, os.strerror(e)); break
    if time.time() - last_stat > 20:
        s = status(fd, 0xF3)
        if s: res['stats_last'] = s
        last_stat = time.time()
else:
    res['ended'] = res['ended'] or 'stopped'
done()
