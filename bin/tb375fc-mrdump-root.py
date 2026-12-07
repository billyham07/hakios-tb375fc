#!/usr/bin/env python3
"""Put an APFS image where XNU reads its root from (from Android, as root) and verify it.

Two user-approved places (docs/experiment-policy.md); XNU only reads them:
  mrdump (default)  sdc81, LUN2 LBA 31170552, 256 MiB (stage0 --ufs-root-mrdump IMAGE)
  --super           the unallocated tail of super (sdc79), from 4 GiB into it: LUN2 LBA 1492992,
                    up to 5 GiB (stage0 --ufs-root-super IMAGE). Refused unless lpdump shows every
                    logical partition ending before that offset and no OTA is in progress.
Nothing is written when the place already starts with the image.

    python3 bin/tb375fc-mrdump-root.py work/artifacts/<dir>/root.apfs
    python3 bin/tb375fc-mrdump-root.py --super .../system.apfs
"""
import argparse, hashlib, re, subprocess, sys
from pathlib import Path

SERIAL = 'HA25JSNJ'
PLACES = {
    # name: (by-name node, expected block device, offset in 4 KiB blocks, size limit in bytes)
    'mrdump': ('/dev/block/by-name/mrdump', '/dev/block/sdc81', 0, 256 << 20),
    'super': ('/dev/block/by-name/super', '/dev/block/sdc79', (4 << 30) // 4096, 5 << 30),
}
TMP = '/data/local/tmp/tb375fc-root.apfs'


def adb(*args, check=True):
    p = subprocess.run(['adb', '-s', SERIAL, *args], capture_output=True, text=True)
    if check and p.returncode:
        sys.exit(f'adb {" ".join(args)} failed: {p.stderr.strip() or p.stdout.strip()}')
    return p.stdout.strip()


def su(cmd, check=True):
    return adb('shell', 'su', '-c', cmd, check=check)


def device_sha(node, skip, size):
    return su(f'dd if={node} bs=4096 skip={skip} count={size // 4096} 2>/dev/null | sha256sum').split()[0]


def super_is_free(offset_blocks):
    """Every super extent ends before the offset, and the OTA state is empty."""
    layout = su('lpdump')
    ends = [int(m.group(1)) for m in re.finditer(r'^super: \d+ \.\. (\d+): ', layout, re.M)]
    if not ends:
        sys.exit('lpdump shows no super layout; stop')
    if max(ends) * 512 > offset_blocks * 4096:
        sys.exit(f'a logical partition reaches sector {max(ends)}, past the image offset; stop')
    if su('cat /metadata/ota/state 2>/dev/null | wc -c') != '0':
        sys.exit('/metadata/ota/state is not empty: an update may be using super; stop')
    return max(ends)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('image', type=Path)
    ap.add_argument('--super', dest='place', action='store_const', const='super', default='mrdump')
    a = ap.parse_args()
    node, dev, skip, limit = PLACES[a.place]
    size = a.image.stat().st_size
    if not size or size > limit or size % 4096:
        sys.exit(f'image must be whole 4 KiB blocks, at most {limit >> 20} MiB for {a.place}')
    h = hashlib.sha256()
    with a.image.open('rb') as f:
        for chunk in iter(lambda: f.read(1 << 24), b''):
            h.update(chunk)
    want = h.hexdigest()
    if su(f'readlink -f {node}') != dev:
        sys.exit(f'{a.place} is not {dev} on this device; stop')
    if a.place == 'super':
        last = super_is_free(skip)
        print(f'super: logical partitions end at sector {last}; image at block {skip} (sector {skip * 8})')
    if device_sha(node, skip, size) == want:
        print(f'{a.place} already holds {a.image} ({size} bytes, sha256 {want})')
        return
    adb('push', str(a.image), TMP)
    su(f'dd if={TMP} of={node} bs=4096 seek={skip} conv=notrunc,fsync 2>&1; rm -f {TMP}')
    got = device_sha(node, skip, size)
    if got != want:
        sys.exit(f'{a.place} readback sha256 {got} != image {want}')
    print(f'{a.place} <- {a.image} ({size} bytes, {size // 4096} blocks at +{skip}, sha256 {want}) verified')


if __name__ == '__main__':
    main()
