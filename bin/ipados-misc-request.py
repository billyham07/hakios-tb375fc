#!/usr/bin/env python3
"""Host-only misc request placement. LUN LBAs are NOT partition-relative LBAs.

This tool never invokes adb/fastboot, writes a device, or grants authorization.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import zlib

ROOT = Path(__file__).resolve().parent.parent


def layout(profile):
    ufs, part = profile['ufs'], profile['misc_partition']
    block = ufs['UFS_RO_BLOCK']
    start, size = part['start_lun_lba'], part['size_bytes']
    first, count = ufs['UFS_RO_TAIL_LBA'], ufs['UFS_RO_TAIL_BLOCKS']
    # This is the audited TB375FC channel, not a general partition writer.
    if (ufs['UFS_RO_LUN'], block, start, size, first, count) != (2, 4096, 8, 524288, 120, 16):
        raise ValueError('not the audited TB375FC LUN2/misc geometry')
    relative = first - start
    offset, tail_bytes = relative * block, count * block
    if ufs['UFS_RO_HEAD_LBA'] != start or offset != 448 * 1024 or offset + tail_bytes != size:
        raise ValueError('misc head/tail mapping mismatch')
    return {'lun': 2, 'block_bytes': block, 'partition_start_lun_lba': start,
            'partition_bytes': size, 'request_lun_lba': first,
            'request_partition_lba': relative, 'tail_partition_lba': relative,
            'tail_offset_bytes': offset, 'tail_bytes': tail_bytes, 'tail_blocks': count}


def arm(before, request, geometry):
    if len(before) != geometry['partition_bytes'] or len(request) != geometry['block_bytes']:
        raise ValueError('expected full 512 KiB misc and one 4096-byte request')
    magic, version, state, _seq, _token, crc = struct.unpack_from('>6I', request)
    if (magic, version, state) != (0x4d314152, 1, 1) or zlib.crc32(request[64:]) != crc:
        raise ValueError('invalid armed M1a request or CRC')
    offset = geometry['tail_offset_bytes']
    result = bytearray(before)
    result[offset:offset + len(request)] = request
    return bytes(result)


def verify_armed(before, armed, request, geometry):
    if armed != arm(before, request, geometry):
        raise ValueError('request misplaced or bytes outside the request block changed')


def verify_dd_result(stdout, stderr, returncode, expected_bytes):
    """Validate textual dd output even if an exec-out transport lost the exit code.

    Device operators must also use adb shell -T for text writes and verify the
    resulting partition bytes/hashes. This function never executes a command.
    """
    text = (stdout + b'\n' + stderr).decode(errors='replace')
    copied = re.findall(r'(?m)^(\d+) bytes[^\n]*copied', text)
    if (returncode != 0 or 'error:' in text.lower() or 'no space left' in text.lower()
            or len(copied) != 1 or int(copied[0]) != expected_bytes):
        raise ValueError('dd failed, missing byte count, or partial transfer; stop before further writes/reboot')


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--profile', type=Path, default=ROOT / 'devices/tb375fc/platform.json')
    ap.add_argument('--before', type=Path, required=True, help='full original 512 KiB misc snapshot')
    ap.add_argument('--request', type=Path, required=True, help='one existing CRC-valid M1a request block')
    ap.add_argument('--verify-armed', type=Path, help='refuse a wrongly placed/prepared partition image')
    ap.add_argument('--out', type=Path, required=True, help='new host-only preparation directory')
    args = ap.parse_args()
    geometry = layout(json.loads(args.profile.read_text()))
    before, request = args.before.read_bytes(), args.request.read_bytes()
    armed = arm(before, request, geometry)
    if args.verify_armed:
        verify_armed(before, args.verify_armed.read_bytes(), request, geometry)
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    (out / 'misc-armed-HOST-ONLY.bin').write_bytes(armed)
    (out / 'request-block.bin').write_bytes(request)
    (out / 'misc-tail-before.bin').write_bytes(before[geometry['tail_offset_bytes']:])
    result = {'scope': 'Host-only placement; not device authorization', 'approved': False,
              'geometry': geometry, 'request_seek_blocks': geometry['request_partition_lba'],
              'restore_tail_seek_blocks': geometry['tail_partition_lba'],
              'restore_tail_count_blocks': geometry['tail_blocks'],
              'hashes': {name: hashlib.sha256(data).hexdigest() for name, data in
                         (('before', before), ('request', request), ('armed', armed))},
              'passed': True}
    (out / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
