#!/usr/bin/env python3
"""Send a WPA2 PMK to a bounded tbwifi=9 session over EP0, without recording key material.

The SSID must match tbwifi_ssid. Pass only a root-readable passphrase file, never a command-line password.
Uses the same userspace usbfs control ioctl as tb375fc-usb-logcap.py; does not claim an interface.
"""
import argparse
import ctypes
import errno
import hashlib
import os
from pathlib import Path
import re
import stat
import sys
import time


class Ctrl(ctypes.Structure):
    _fields_ = [('type', ctypes.c_uint8), ('request', ctypes.c_uint8), ('value', ctypes.c_uint16),
                ('index', ctypes.c_uint16), ('length', ctypes.c_uint16), ('timeout', ctypes.c_uint),
                ('data', ctypes.c_void_p)]


libc = ctypes.CDLL(None, use_errno=True)


def control(fd, request, value=0, index=0, read=False):
    buf = ctypes.create_string_buffer(256)
    c = Ctrl(0xc0 if read else 0x40, request, value, index, 256 if read else 0, 2000,
             ctypes.cast(buf, ctypes.c_void_p) if read else None)
    n = libc.ioctl(fd, ctypes.c_ulong(0xc0185500), ctypes.byref(c))
    if n < 0:
        e = ctypes.get_errno()
        raise OSError(e, os.strerror(e))
    return buf.raw[:n].decode('ascii', errors='replace') if read else ''


def find_device():
    for p in Path('/sys/bus/usb/devices').iterdir():
        try:
            if (p / 'idVendor').read_text().strip() == '1209' and (p / 'idProduct').read_text().strip() == '0001':
                return '/dev/bus/usb/%03d/%03d' % (int((p / 'busnum').read_text()), int((p / 'devnum').read_text()))
        except OSError:
            continue
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--ssid', required=True)
    ap.add_argument('--passphrase-file', required=True, type=Path)
    ap.add_argument('--seconds', type=int, default=450)
    a = ap.parse_args()
    ssid = a.ssid.encode()
    if not 1 <= len(ssid) <= 32:
        ap.error('SSID must be 1..32 bytes')
    fd = os.open(a.passphrase_file, os.O_RDONLY | os.O_NOFOLLOW)
    try:
        st = os.fstat(fd)
        if not stat.S_ISREG(st.st_mode) or st.st_mode & 0o077 or st.st_uid != os.geteuid():
            ap.error('passphrase file must be a private regular file owned by this user')
        password = os.read(fd, 128).rstrip(b'\r\n')
    finally:
        os.close(fd)
    if len(password) == 64 and re.fullmatch(b'[0-9A-Fa-f]{64}', password):
        pmk = bytes.fromhex(password.decode())
    elif 8 <= len(password) <= 63:
        pmk = hashlib.pbkdf2_hmac('sha1', password, ssid, 4096, 32)
    else:
        ap.error('passphrase file does not contain a WPA2 passphrase or PSK')
    del password
    deadline = time.monotonic() + a.seconds
    device = None
    last = None
    sent = False
    try:
        while time.monotonic() < deadline:
            if device is None:
                path = find_device()
                if path:
                    device = os.open(path, os.O_RDWR)
                    utc = int(time.time())
                    try:
                        control(device, 0xf8, utc & 0xffff, (utc >> 16) & 0xffff)
                        print('Device UTC synchronized from host', flush=True)
                    except OSError as e:
                        if e.errno != errno.EPIPE:
                            raise
                        print('Clock sync unsupported by this candidate; continuing', flush=True)
                else:
                    time.sleep(0.25)
                    continue
            status = control(device, 0xf7, read=True)
            if status != last:
                print(status, flush=True)
                last = status
            fields = dict(re.findall(r'(\w+)=(\d+)', status))
            if not sent and fields.get('ready') == '1':
                words = [int.from_bytes(pmk[i:i + 2], 'little') for i in range(0, 32, 2)]
                for i, v in enumerate(words):
                    control(device, 0xf6, v, i)
                control(device, 0xf6, sum(words) & 0xffff, 0x100)
                del words, pmk
                sent = True
                print('PMK submitted to kernel RAM; join requested', flush=True)
            if sent and fields.get('phase') == '4':
                print('WPA2 station joined', flush=True)
                return 0
            if sent and fields.get('error', '0') != '0':
                print('Join failed: errno ' + fields['error'], flush=True)
                return 1
            time.sleep(0.5)
        print('Timed out waiting for Wi-Fi session/join', file=sys.stderr)
        return 1
    except OSError as e:
        print('USB control failed: ' + os.strerror(e.errno), file=sys.stderr)
        return 1
    finally:
        if device is not None:
            os.close(device)


if __name__ == '__main__':
    sys.exit(main())
