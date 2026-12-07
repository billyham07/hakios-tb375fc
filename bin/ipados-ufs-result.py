#!/usr/bin/env python3
"""Decode tb375fc,ufs-ro; optionally compare to a full Android misc snapshot.

Read-only, host-only. A mismatch in block 0 may be an A/B boot-control update;
keep both preboot and postboot snapshots when interpreting that result.
"""
import argparse
import json
from pathlib import Path
import struct
import sys
import zlib

REGS = ['CAP', 'VER', 'HCE', 'HCS', 'UTRLBA', 'UTRLBAU', 'UTRLRSR', 'UTRLDBR',
        'UTMRLDBR', 'IE', 'IS', 'UTRLCNR', 'AHIT', 'UTRIACR', 'UTMRLRSR']
STATUS = ['ok', 'entry-not-supported', 'precheck-refused', 'stop-failed',
          'list-switch-failed', 'policy-refused', 'command-timeout',
          'command-response-error', 'restore-failed-watchdog', 'dma-address-unsupported']

def decode(raw, misc=None):
    if len(raw) != 248:
        raise ValueError(f'expected 248-byte UFS property, got {len(raw)}')
    w = struct.unpack('>62I', raw)
    if w[:2] != (0x55465331, 1) or w[6:9] != (2, 4096, 8) or w[11] != 120:
        raise ValueError('UFS property version or fixed address profile mismatch')
    r = {'status': STATUS[w[2]] if w[2] < len(STATUS) else f'unknown-{w[2]}',
         'status_code': w[2], 'restored': bool(w[3]), 'commands': w[4], 'completed': w[5],
         'lun': w[6], 'logical_block_size': w[7], 'head_lba': w[8], 'head_bytes': w[9],
         'head_crc32': f'{w[10]:08x}', 'tail_lba': w[11], 'tail_bytes': w[12],
         'tail_crc32': f'{w[13]:08x}', 'ocs': w[14], 'stage': w[15] >> 24,
         'response': f'{w[15] & 0xffffff:06x}',
         'before': dict(zip(REGS, (hex(v) for v in w[16:31]))),
         'after': dict(zip(REGS, (hex(v) for v in w[31:46]))),
         'head_prefix_hex' if w[9] else 'last_response_prefix_hex': raw[184:].hex()}
    r['passed'] = w[2] == 0 and w[3:6] == (1, 3, 3) and w[9] == 4096 and w[12] == 65536
    if misc is not None:
        if len(misc) != 512 * 1024:
            raise ValueError('misc snapshot must be the full 512 KiB partition')
        head, tail = misc[:4096], misc[448 * 1024:]
        r['comparison'] = {'head_crc32_matches': w[9] == 4096 and zlib.crc32(head) == w[10],
            'head_prefix_matches': w[9] == 4096 and raw[184:] == head[:64],
            'tail_64k_crc32_matches': w[12] == 65536 and zlib.crc32(tail) == w[13]}
        r['passed'] = r['passed'] and all(r['comparison'].values())
    return r

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('property', type=Path)
    ap.add_argument('--misc', type=Path)
    args = ap.parse_args()
    r = decode(args.property.read_bytes(), args.misc.read_bytes() if args.misc else None)
    print(json.dumps(r, indent=2))
    return 0 if r['passed'] else 1

if __name__ == '__main__':
    sys.exit(main())
