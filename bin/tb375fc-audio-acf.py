#!/usr/bin/env python3
"""Extract this board's AW88394 Music data from its private vendor ACF.

Layout/byte order: lenovo-mt8792-modules sound/soc/codecs/aw883xx/
aw883xx_{data_type.h,bin_parse.c,c}. Generated firmware stays under work/.
"""
import argparse
import hashlib
import struct
from pathlib import Path


def u32(data, offset=0):
    return struct.unpack_from('<I', data, offset)[0]


def crc8(data):
    crc = 0
    for byte in data:
        for _ in range(8):
            crc = ((crc ^ 0x18) >> 1) | 0x80 if (crc ^ byte) & 1 else crc >> 1
            byte >>= 1
    return crc


def bins(data):
    checksum, version, kind, data_version, size = struct.unpack_from('<5I', data)
    assert version == 0x01000000 and data_version == 1
    assert len(data) == 60 + size and sum(data[4:]) & 0xffffffff == checksum
    payload = data[60:]
    if kind == 0x2000:
        count = u32(payload)
        for i in range(count):
            offset, length = struct.unpack_from('<II', payload, 4 + 8 * i)
            yield from bins(payload[offset:offset + length])
    elif kind == 0:
        count = u32(payload)
        assert len(payload) == 4 + count * 4
        yield 'reg', 0, payload[4:]
    elif kind == 0x10:
        address, count, width = struct.unpack_from('<3I', payload)
        assert len(payload) == 12 + count * width and width == 4
        yield 'cfg', address, payload[12:]
    elif kind == 0x21:
        _, address, length = struct.unpack_from('<3I', payload)
        assert len(payload) == 12 + length
        yield 'fw', address, payload[12:]
    # 0x12 is the vendor's descriptive project metadata, not sent to hardware.


def extract(path):
    data = path.read_bytes()
    header = struct.unpack_from('<I24s16s4s5I3I', data)
    ident, _, _, _, _, table_size, count, offset, version, *_ = header
    assert ident == 0x0a15f908 and version == 1 and table_size == count * 64
    channels = {}
    for i in range(count):
        kind, name, channel, bus, addr, profile, section, size, pos, crc, *_ = struct.unpack_from(
            '<I16s4H4I5I', data, offset + 64 * i)
        part = data[pos:pos + size]
        assert len(part) == size and crc8(part) == crc
        if kind == 2 and profile == 0 and section == 7:
            assert name.rstrip(b'\0') == b'aw88394' and channel not in channels
            channels[channel] = dict((name, (base, blob)) for name, base, blob in bins(part))
    assert sorted(channels) == [0, 1, 2, 3]
    return data, channels


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('acf', type=Path)
    ap.add_argument('--out', type=Path, required=True)
    args = ap.parse_args()
    data, channels = extract(args.acf)
    lines = [f'/* Generated from {args.acf.name}, SHA256 {hashlib.sha256(data).hexdigest()} */',
             '#define TBA_PROFILE_AVAILABLE 1']
    for channel, parts in sorted(channels.items()):
        assert set(parts) == {'reg', 'cfg', 'fw'}
        for kind, (base, blob) in parts.items():
            words = struct.unpack('<' + 'H' * (len(blob) // 2), blob)
            lines.append(f'static const uint16_t a_{kind}{channel}[] = {{')
            for i in range(0, len(words), 12):
                lines.append('    ' + ', '.join(f'0x{v:04x}' for v in words[i:i + 12]) + ',')
            lines.append('};')
            lines.append(f'#define A_{kind.upper()}{channel}_BASE 0x{base:04x}')
        print(f'channel {channel}: ' + ', '.join(f'{k}={len(v[1])}B@{v[0]:04x}' for k, v in parts.items()))
    lines.append('static const struct a_profile_data { const uint16_t *reg, *fw, *cfg; unsigned nreg, nfw, ncfg; uint16_t fwbase, cfgbase; } a_profiles[4] = {')
    for ch in range(4):
        lines.append('    { a_reg%d, a_fw%d, a_cfg%d, sizeof(a_reg%d)/4, sizeof(a_fw%d)/2, sizeof(a_cfg%d)/2, A_FW%d_BASE, A_CFG%d_BASE },' % ((ch,) * 8))
    lines.append('};')
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text('\n'.join(lines) + '\n')


if __name__ == '__main__':
    main()
