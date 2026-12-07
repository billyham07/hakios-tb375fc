#!/usr/bin/env python3
"""Generate HakiOS RWCISP02 camera colour tuning files (camera-wide.isp, camera-front.isp)
for TB375FC from:
  1. MT6897 vendor ISP_param.db (5 colour-temperature 3x3 CCM matrices + AWB gains in fwccm)
  2. Device-specific factory EEPROM@0x50 dumps (15x15x4 Q13 LSC grid + per-unit 5100K AWB ratio)

Usage:
  tb375fc-cam-tuning.py <ISP_param.db> <eeprom.bin> <out.isp>
"""
import sqlite3, struct, sys

LSC_W, LSC_H = 17, 13
# 5 CCT bands matching MTK fwccm order CT[4]..CT[0] (ascending CCT: A -> U30 -> TL84 -> D50 -> D65)
CCT_BANDS = [
    (4, 2700.0, 2950.0, 2850.0),  # Tungsten A
    (3, 3100.0, 3550.0, 3300.0),  # U30 / warm LED
    (2, 3850.0, 4450.0, 4100.0),  # TL84 / CWF
    (1, 4850.0, 5650.0, 5100.0),  # D50
    (0, 6200.0, 7500.0, 6500.0),  # D65 / D75
]


def s13(x):
    x &= 0x1fff
    return x - 8192 if x >= 4096 else x


def read_fwccm(db_path):
    con = sqlite3.connect(db_path)
    fwccm, fwccm_sz = con.execute("SELECT fwccm, fwccmSize FROM isp_all_Param").fetchone()
    con.close()
    ent = fwccm[fwccm_sz:2 * fwccm_sz]  # entry[1]: normal photo/preview
    v = struct.unpack('<93I', ent)
    n = v[0]
    assert n >= 5, f"expected >=5 CCMs, got {n}"
    ccms = {}
    awb = {}
    for k in range(5):
        c00, c01, c02 = s13(v[2 + k]), s13(v[2 + k] >> 16), s13(v[12 + k])
        c10, c11, c12 = s13(v[22 + k]), s13(v[22 + k] >> 16), s13(v[32 + k])
        c20, c21, c22 = s13(v[42 + k]), s13(v[42 + k] >> 16), s13(v[52 + k])
        mat = [x / 512.0 for x in (c00, c01, c02, c10, c11, c12, c20, c21, c22)]
        # Normalize each row to sum exactly to 1.0
        for row in range(3):
            s = sum(mat[row * 3:(row + 1) * 3])
            if abs(s) > 1e-3:
                for col in range(3):
                    mat[row * 3 + col] /= s
        ccms[k] = mat
        rg_gain = v[82 + k] / 512.0  # G/R gain
        bg_gain = v[62 + k] / 512.0  # G/B gain
        awb[k] = (1.0 / rg_gain, 1.0 / bg_gain)  # sensor R/G, B/G
    return ccms, awb


def read_eeprom(eep_path):
    eep = open(eep_path, 'rb').read()
    assert len(eep) >= 0x795, f"EEPROM too short: {len(eep)}"

    # AWB unit/golden ratio (0x2c..0x3b)
    ur, ugr, ugb, ub, gr, ggr, ggb, gb = struct.unpack_from('>8H', eep, 0x2c)
    ug = 0.5 * (ugr + ugb)
    gg = 0.5 * (ggr + ggb)
    unit_rg, unit_bg = ur / ug, ub / ug
    gold_rg, gold_bg = gr / gg, gb / gg
    scale_rg = unit_rg / gold_rg
    scale_bg = unit_bg / gold_bg

    # LSC: 68-byte header + 15x15x4 interleaved (B, Gb, Gr, R) uint16 Q13 (8192 = 1.0)
    lsc = eep[0x48:0x794]
    assert len(lsc) == 1868
    body = struct.unpack('<900H', lsc[68:])
    # Reorder PixId=0 (B, Gb, Gr, R) -> RWCISP02 (R, Gr, Gb, B) and resample 15x15 -> 17x13
    src_ch = [3, 2, 1, 0]  # R, Gr, Gb, B
    grids = []
    for ch in src_ch:
        g15 = [[body[(y * 15 + x) * 4 + ch] / 8192.0 for x in range(15)] for y in range(15)]
        out = []
        for y in range(LSC_H):
            fy = y * 14.0 / (LSC_H - 1)
            y0 = min(int(fy), 13)
            ty = fy - y0
            for x in range(LSC_W):
                fx = x * 14.0 / (LSC_W - 1)
                x0 = min(int(fx), 13)
                tx = fx - x0
                v00 = g15[y0][x0]
                v10 = g15[y0][x0 + 1]
                v01 = g15[y0 + 1][x0]
                v11 = g15[y0 + 1][x0 + 1]
                val = (v00 * (1 - tx) + v10 * tx) * (1 - ty) + (v01 * (1 - tx) + v11 * tx) * ty
                out.append(max(1.0, val))
        grids.extend(out)
    return grids, (unit_rg, unit_bg, scale_rg, scale_bg)


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    db_path, eep_path, out_path = sys.argv[1:4]
    ccms, awb = read_fwccm(db_path)
    lsc_grid, (urg, ubg, srg, sbg) = read_eeprom(eep_path)

    # Build RWCISP02:
    # 1. CCM tree: 1 lux range [0, 1000], 5 ascending CCT ranges
    out = bytearray(b'RWCISP02')
    out += struct.pack('<I', 1)
    out += struct.pack('<2fI', 0.0, 1000.0, len(CCT_BANDS))
    for k, c_lo, c_hi, _cct in CCT_BANDS:
        out += struct.pack('<2f9f', c_lo, c_hi, *ccms[k])

    # 2. LSC tree: 1 lux range [0, 1000], 1 CCT range [1000, 12000] with unit-calibrated EEPROM grid
    out += struct.pack('<I', 1)
    out += struct.pack('<2fI', 0.0, 1000.0, 1)
    out += struct.pack('<2f%df' % len(lsc_grid), 1000.0, 12000.0, *lsc_grid)

    # 3. Reference lights (bluest -> reddest: D65 -> D50 -> TL84 -> U30 -> A), scaled by unit/golden EEPROM AWB
    refs = []
    for k, _lo, _hi, cct in reversed(CCT_BANDS):
        rg, bg = awb[k]
        refs.append((rg * srg, bg * sbg, cct))
    out += struct.pack('<I', len(refs))
    for rg, bg, cct in refs:
        out += struct.pack('<3f', rg, bg, cct)

    open(out_path, 'wb').write(out)
    c0 = [lsc_grid[c * LSC_W * LSC_H] for c in range(4)]
    mid = [lsc_grid[c * LSC_W * LSC_H + (LSC_H // 2) * LSC_W + (LSC_W // 2)] for c in range(4)]
    print(f"Wrote {out_path} ({len(out)} B): 5 CCMs, EEPROM LSC corner=({c0[0]:.2f},{c0[1]:.2f},{c0[2]:.2f},{c0[3]:.2f}) "
          f"center=({mid[0]:.2f},{mid[1]:.2f},{mid[2]:.2f},{mid[3]:.2f}), AWB unit=({urg:.3f},{ubg:.3f}) scale=({srg:.3f},{sbg:.3f})")


if __name__ == '__main__':
    main()
