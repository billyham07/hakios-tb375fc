#!/usr/bin/env python3
"""Offline inspection of the exact TB375FC paired LK; no device operations.

Run from the project directory with work/analysis-venv/bin/python. Offsets are specific to
this SHA256, not a general-purpose disassembler or a runtime capability probe.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from capstone import Cs, CS_ARCH_ARM64, CS_MODE_LITTLE_ENDIAN

EXPECTED_SHA256 = 'c944247d201586107f447e3a2fbbca6f3ccbfee682019e335eff74a9aa8e33a8'
BASE = 0xffff000050700000
REGISTER = 0x6ffc
EXPECTED_REFS = [0x7b1c, 0x7b38, 0x7b54, 0x7b70, 0x7b8c, 0x7ba8,
                 0x7bc4, 0x7c30, 0xb864, 0xb880, 0xb89c, 0xb8b8,
                 0xb8d8, 0xb8f4, 0xb914]
# Register-call instruction, string offset, handler source (GOT or local code).
DIRECT = [
    (0x7b1c, 0xbb585, 'got', 0x1027d8),
    (0x7b38, 0xb3a16, 'got', 0x1027e0),
    (0x7b54, 0xbb58d, 'got', 0x1027e8),
    (0x7b70, 0xd168c, 'got', 0x1027f0),
    (0x7b8c, 0xcd7f8, 'got', 0x1027f8),
    (0x7ba8, 0xc704d, 'got', 0x102800),
    (0x7bc4, 0xd01a9, 'got', 0x102808),
    (0xb864, 0xd2a0f, 'code', 0xb918),
    (0xb880, 0xbcbc4, 'code', 0xb9d4),
    (0xb89c, 0xafe7f, 'code', 0xbb48),
    (0xb8b8, 0xba183, 'code', 0xb83c),
    (0xb8d8, 0xc5e3d, 'code', 0xbc18),
    (0xb8f4, 0xaea18, 'code', 0xbdc4),
    (0xb914, 0xb28c6, 'code', 0xbc18),
]


def inspect(image):
    sha = hashlib.sha256(image).hexdigest()
    if sha != EXPECTED_SHA256:
        raise ValueError('Unrecognized LK hash; refusing firmware-specific offsets')
    segments = []
    off = 0
    while off + 512 <= len(image) and struct.unpack_from('<I', image, off)[0] == 0x58881688:
        size = struct.unpack_from('<I', image, off + 4)[0]
        header = struct.unpack_from('<I', image, off + 52)[0]
        if header != 512 or off + header + size > len(image):
            raise ValueError('Invalid segment bounds')
        name = image[off + 8:off + 40].split(b'\0')[0].decode('ascii')
        segments.append({'name': name, 'offset': hex(off), 'header_bytes': header, 'size': size})
        off = (off + header + size + 15) & ~15
    if not segments or segments[0]['name'] != 'lk':
        raise ValueError('Primary LK segment missing')
    lk = image[512:512 + segments[0]['size']]

    def u64(addr):
        return struct.unpack_from('<Q', lk, addr)[0]

    def cstring(addr):
        if not 0 <= addr < len(lk):
            raise ValueError('String outside primary LK')
        end = lk.index(0, addr)
        if end - addr > 160:
            raise ValueError('Unexpected string length')
        return lk[addr:end].decode('ascii')

    refs = []
    # Enumerate aligned B/BL words in the primary image; data hits, if any, are
    # not silently accepted as code. Exact-reference verification fails closed.
    for addr in range(0, len(lk) - 3, 4):
        word = struct.unpack_from('<I', lk, addr)[0]
        if word & 0x7c000000 != 0x14000000:
            continue
        imm = word & 0x3ffffff
        if imm & (1 << 25):
            imm -= 1 << 26
        if addr + imm * 4 == REGISTER:
            refs.append(addr)
    if refs != EXPECTED_REFS:
        raise ValueError(f'Unexpected register references: {refs}')

    commands = []
    for call, string, kind, handler in DIRECT:
        address = u64(handler) - BASE if kind == 'got' else handler
        commands.append({'command': cstring(string), 'source': 'direct',
                         'register_call': hex(call), 'string_offset': hex(string),
                         'handler_offset': hex(address)})
    start, end = u64(0x102818) - BASE, u64(0x102810) - BASE
    if (start, end) != (0x102298, 0x1024a8):
        raise ValueError('Unexpected linked table bounds')
    for addr in range(start, end, 24):
        flag1, flag2, name, handler = struct.unpack_from('<IIQQ', lk, addr)
        commands.append({'command': cstring(name - BASE), 'source': 'linked_table',
                         'record_offset': hex(addr), 'register_call': '0x7c30',
                         'handler_offset': hex(handler - BASE), 'flags': [flag1, flag2]})
    md = Cs(CS_ARCH_ARM64, CS_MODE_LITTLE_ENDIAN)
    assembly = []
    for start, end in [(0x6ffc, 0x706c), (0x7b00, 0x7c38), (0xb840, 0xb918),
                       (0x8cb4, 0x8cd4), (0x125e0, 0x12614)]:
        assembly.append(f'\n# primary LK relative offsets {start:#x}..{end:#x}')
        assembly.extend(f'{i.address:08x}: {i.mnemonic} {i.op_str}'
                        for i in md.disasm(lk[start:end], start))
    result = {
        'image_sha256': sha, 'segments': segments, 'link_virtual_base': hex(BASE),
        'scope': 'Primary lk: identified direct registrations and linked command table only',
        'runtime_fastboot_tested': False,
        'other_segments_or_dynamic_registration_excluded': False,
        'registration_function_offset': hex(REGISTER),
        'direct_branch_references': [hex(a) for a in refs],
        'commands': commands,
        'boot_in_identified_registrations': any(c['command'] == 'boot' for c in commands),
        'warning': 'No boot registration in this evidence is not a proof of all runtime paths',
    }
    return result, '\n'.join(assembly) + '\n'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('out', type=Path)
    args = parser.parse_args()
    result, assembly = inspect(args.image.read_bytes())
    # New directory only: never overwrite files already listed in an evidence manifest.
    args.out.mkdir(parents=True, exist_ok=False)
    (args.out / 'lk-fastboot-static.json').write_text(json.dumps(result, indent=2) + '\n')
    (args.out / 'lk-fastboot-static.asm').write_text(assembly)
    print(f"Identified {len(result['commands'])} registrations; boot present: "
          f"{result['boot_in_identified_registrations']}; runtime not tested")
    print(args.out)


if __name__ == '__main__':
    main()
