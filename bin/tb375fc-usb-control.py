#!/usr/bin/env python3
"""Resident iPadOS status, orderly LOS return, and host heartbeat monitor (userspace usbfs)."""
import argparse
import importlib.util
import os
from pathlib import Path
import re
import time

spec = importlib.util.spec_from_file_location('tb375fc_usb', Path(__file__).with_name('tb375fc-usb-pmk.py'))
usb = importlib.util.module_from_spec(spec)
spec.loader.exec_module(usb)


def request_return():
    path = usb.find_device()
    if not path:
        raise OSError('iPadOS USB device not present')
    fd = os.open(path, os.O_RDWR)
    try:
        usb.control(fd, 0xf9, 0x4c4f)
    finally:
        os.close(fd)


def request_wake():
    path = usb.find_device()
    if not path:
        raise OSError('iPadOS USB device not present')
    fd = os.open(path, os.O_RDWR)
    try:
        usb.control(fd, 0xfb, 0x574b)
    finally:
        os.close(fd)


def monitor(seconds=0, log=print, ended=lambda: False):
    """Watch indefinitely by default; a finite host test requests orderly return at its end.

    USB removal is observed, not confused with a valid heartbeat. Hardware recovery remains
    the devloop caller's job; the kernel watchdog also observes a stuck USB poll worker.
    """
    began = last_change = time.monotonic()
    last_uptime = None
    next_log = 0
    while True:
        if ended():
            log('resident session ended outside host control')
            return
        try:
            path = usb.find_device()
            if not path:
                raise OSError('USB absent')
            fd = os.open(path, os.O_RDWR)
            try:
                status = usb.control(fd, 0xfa, read=True)
                m = re.search(r'uptime=(\d+)', status)
                if not m:
                    raise OSError('heartbeat unsupported or malformed')
                uptime = int(m[1])
                if last_uptime != uptime:
                    last_change = time.monotonic()
                    last_uptime = uptime
                if time.monotonic() >= next_log:
                    log('USB heartbeat ' + status)
                    next_log = time.monotonic() + 30
                if seconds and time.monotonic() - began >= seconds:
                    usb.control(fd, 0xf9, 0x4c4f)
                    log('host observation complete; orderly LOS return requested')
                    return
                if time.monotonic() - last_change > 40:
                    usb.control(fd, 0xf9, 0x4c4f)
                    log('USB uptime stalled; orderly LOS return requested')
                    return
            finally:
                os.close(fd)
        except OSError as e:
            if time.monotonic() - last_change > (180 if last_uptime is None else 90):
                raise RuntimeError('resident USB heartbeat lost: ' + str(e)) from e
        except KeyboardInterrupt:
            request_return()
            log('interrupted; orderly LOS return requested')
            return
        time.sleep(1)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('action', choices=['status', 'return', 'wake', 'watch'])
    ap.add_argument('--seconds', type=int, default=0, help='watch duration; 0 = until explicitly returned')
    a = ap.parse_args()
    if a.seconds < 0:
        ap.error('--seconds must be nonnegative')
    if a.action == 'return':
        request_return()
        print('Orderly LOS return requested')
    elif a.action == 'wake':
        request_wake()
        print('USB wake requested')
    elif a.action == 'watch':
        monitor(a.seconds, lambda s: print(s, flush=True))
    else:
        path = usb.find_device()
        if not path:
            ap.error('iPadOS USB device not present')
        fd = os.open(path, os.O_RDWR)
        try:
            print(usb.control(fd, 0xfa, read=True))
            print(usb.control(fd, 0xf7, read=True))
        finally:
            os.close(fd)


if __name__ == '__main__':
    main()
