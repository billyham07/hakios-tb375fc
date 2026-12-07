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


def reflect(ref, bits):
    value = 0
    for i in range(1, bits + 1):
        if ref & 1:
            value |= 1 << (bits - i)
        ref >>= 1
    return value


def aw_dsp_crc32(data):
    """AW88394 (PID 0x2049) DSP cfg CRC32 (aw_pid_2049_calc_dsp_cfg_crc32)."""
    crc = 0xffffffff
    for byte in data:
        bit = 1
        while bit < 256:
            if crc & 0x80000000:
                crc = ((crc << 1) & 0xffffffff) ^ 0x1EDC6F41
            else:
                crc = (crc << 1) & 0xffffffff
            if byte & bit:
                crc ^= 0x1EDC6F41
            bit <<= 1
    return reflect(crc, 32) ^ 0xffffffff


def parse_monitor(part):
    """Parse ACF_SEC_TYPE_MONITOR (buntOS 0166 aw_dev_monitor_parse)."""
    if len(part) < 84:
        return None
    hdr = struct.unpack_from('<II16s15I', part)
    csum, ver, _, _, mtime, _, flags = hdr[0], hdr[1], hdr[2], hdr[3], hdr[4], hdr[5], hdr[6]
    vnum, vsz, voff = hdr[12], hdr[13], hdr[14]
    if ver != 0x00010100 or (sum(part[4:]) & 0xffffffff) != csum:
        return None
    if (flags & 0x51) != 0x51 or not vnum or vnum > 8 or vsz != 12 or voff + vnum * 12 > len(part):
        return None
    rows = []
    for i in range(vnum):
        min_mv, max_mv, _, _, vmax = struct.unpack_from('<hhHHi', part, voff + i * 12)
        rows.append((min_mv, max_mv, vmax))
    return mtime or 5000, rows


def extract(path):
    data = path.read_bytes()
    header = struct.unpack_from('<I24s16s4s5I3I', data)
    ident, _, _, _, _, table_size, count, offset, version, *_ = header
    assert ident == 0x0a15f908 and version == 1 and table_size == count * 64
    channels = {}
    monitors = {}
    for i in range(count):
        kind, name, channel, bus, addr, profile, section, size, pos, crc, *_ = struct.unpack_from(
            '<I16s4H4I5I', data, offset + 64 * i)
        part = data[pos:pos + size]
        assert len(part) == size and crc8(part) == crc
        if kind == 2 and profile == 0 and section == 7:
            assert name.rstrip(b'\0') == b'aw88394' and channel not in channels
            channels[channel] = dict((name, (base, blob)) for name, base, blob in bins(part))
        elif kind == 2 and profile == 0 and section == 10 and channel not in monitors:
            mon = parse_monitor(part)
            if mon is not None:
                monitors[channel] = mon
    assert sorted(channels) == [0, 1, 2, 3]
    return data, channels, monitors


def parse_cali(path):
    if not path or not path.is_file():
        return [0, 0, 0, 0]
    vals = [int(x.strip()) for x in path.read_text().replace('\n', ',').split(',') if x.strip()]
    if len(vals) < 4:
        return [0, 0, 0, 0]
    return vals[:4]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('acf', type=Path)
    ap.add_argument('--cali', type=Path, default=None, help='Optional aw_cali.bin (4 comma-separated milliohm values)')
    ap.add_argument('--out', type=Path, required=True)
    args = ap.parse_args()
    data, channels, monitors = extract(args.acf)
    cali_re = parse_cali(args.cali)
    lines = [f'/* Generated from {args.acf.name}, SHA256 {hashlib.sha256(data).hexdigest()} */',
             '#define TBA_PROFILE_AVAILABLE 1']
    dsp_crc = []
    dsp_fw_ver = []
    for channel, parts in sorted(channels.items()):
        assert set(parts) == {'reg', 'cfg', 'fw'}
        for kind, (base, blob) in parts.items():
            words = struct.unpack('<' + 'H' * (len(blob) // 2), blob)
            lines.append(f'static const uint16_t a_{kind}{channel}[] = {{')
            for i in range(0, len(words), 12):
                lines.append('    ' + ', '.join(f'0x{v:04x}' for v in words[i:i + 12]) + ',')
            lines.append('};')
            lines.append(f'#define A_{kind.upper()}{channel}_BASE 0x{base:04x}')
        fbase, fblob = parts['fw']
        cbase, cblob = parts['cfg']
        fw_off = (0x8cd0 - fbase) * 2
        fw_ver = struct.unpack_from('<H', fblob, fw_off)[0] if 0 <= fw_off <= len(fblob) - 2 else 0xffff
        crc_off = (0x9f42 - cbase) * 2
        crc_val = aw_dsp_crc32(cblob[:crc_off]) if 0 < crc_off <= len(cblob) else 0
        dsp_fw_ver.append(fw_ver)
        dsp_crc.append(crc_val)
        print(f'channel {channel}: ' + ', '.join(f'{k}={len(v[1])}B@{v[0]:04x}' for k, v in parts.items()) +
              f', fw_ver=0x{fw_ver:04x}, crc=0x{crc_val:08x}, cali_re={cali_re[channel]}')
    lines.append('static const struct a_profile_data { const uint16_t *reg, *fw, *cfg; unsigned nreg, nfw, ncfg; uint16_t fwbase, cfgbase; uint16_t fw_ver; uint32_t cfg_crc; } a_profiles[4] = {')
    for ch in range(4):
        lines.append('    { a_reg%d, a_fw%d, a_cfg%d, sizeof(a_reg%d)/4, sizeof(a_fw%d)/2, sizeof(a_cfg%d)/2, A_FW%d_BASE, A_CFG%d_BASE, 0x%04x, 0x%08xu },' %
                     (ch, ch, ch, ch, ch, ch, ch, ch, dsp_fw_ver[ch], dsp_crc[ch]))
    lines.append('};')
    lines.append('static const uint32_t a_cali_re[4] = { %u, %u, %u, %u };' % tuple(cali_re))
    period_ms = monitors[0][0] if 0 in monitors else 5000
    lines.append(f'#define TBA_MON_PERIOD_MS {period_ms}u')
    lines.append('struct a_mon_row { int16_t min_mv, max_mv; int32_t vmax; };')
    lines.append('static const uint8_t a_mon_nrows[4] = { %u, %u, %u, %u };' %
                 tuple(len(monitors[ch][1]) if ch in monitors else 0 for ch in range(4)))
    lines.append('static const struct a_mon_row a_mon_rows[4][8] = {')
    for ch in range(4):
        rows = monitors[ch][1] if ch in monitors else []
        entries = ', '.join(f'{{ {mn}, {mx}, {vm} }}' for mn, mx, vm in rows)
        lines.append(f'    {{ {entries} }},')
    lines.append('};')
    if monitors:
        print(f'monitor: period={period_ms}ms rows={len(monitors[0][1])} ({monitors[0][1][0][0]}..{monitors[0][1][-1][1]} mV)')
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text('\n'.join(lines) + '\n')


if __name__ == '__main__':
    main()
