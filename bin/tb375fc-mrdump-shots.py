#!/usr/bin/env python3
"""Pull XNU screenshots (boot-arg tbshot=N) from the mrdump ring and save PNGs.

Layout (devices/tb375fc/drivers/storage/hakios.tb375fc_ufs_ro.c shot_take()): mrdump is a ring of
slots, slot = 1 header block + the frame (stride*height bytes). Header (big-endian u32, the driver's SCSI put32):
  0 magic "TBSH"  4 version  8 seq  12 uptime ms  16 width  20 height  24 stride  28 blocks
  32 write ms  36/40 framebuffer PA  44 slot pitch (0 = blocks + 1)  48 tag (kern.tbshot_now, 0 = periodic).
A slot whose header is not TBSH is empty or torn.

  tb375fc-mrdump-shots.py --clear          zero every slot header (before a run)
  tb375fc-mrdump-shots.py OUTDIR [--all]   newest shot (or all) -> OUTDIR/shot-<seq>.png (+ half-size)
"""
import argparse, struct, subprocess, sys
from pathlib import Path

SERIAL = 'HA25JSNJ'
NODE = '/dev/block/by-name/mrdump'
EXPECT = '/dev/block/sdc81'
MRD_BLOCKS = 65536
TMP = '/data/local/tmp/tbshot.raw'


def adb(*args, binary=False):
    p = subprocess.run(['adb', '-s', SERIAL, *args], capture_output=True)
    if p.returncode:
        sys.exit(f'adb {" ".join(args)} failed: {p.stderr.decode(errors="replace").strip()}')
    return p.stdout if binary else p.stdout.decode(errors='replace')


def su(cmd, binary=False):
    return adb('exec-out', 'su', '-c', cmd, binary=binary)


def headers(slot_blocks):
    out = []
    for slot in range(MRD_BLOCKS // slot_blocks):
        raw = su(f'dd if={NODE} bs=4096 skip={slot * slot_blocks} count=1 2>/dev/null', binary=True)
        if len(raw) == 4096 and raw[:4] == b'HSBT':
            f = struct.unpack_from('>13I', raw)
            out.append(dict(slot=slot, seq=f[2], uptime_ms=f[3], width=f[4], height=f[5], stride=f[6],
                            blocks=f[7], write_ms=f[8], pa=f[9] | f[10] << 32, tag=f[12]))
    return out


def probe_slot_blocks():
    # Slot 0 header tells the geometry; it is always the first slot written. Word 11 is the slot
    # pitch when the writer gives it (UEFI's scaled shots keep the XNU pitch); else blocks + 1.
    raw = su(f'dd if={NODE} bs=4096 count=1 2>/dev/null', binary=True)
    if raw[:4] != b'HSBT':
        return None
    f = struct.unpack_from('>12I', raw)
    return f[11] or f[7] + 1


UEFI_LOG_BLOCK = 64512   # Tb375fcDiagDxe: "TBUL" header + text, 4 MiB


def uefi_log(out):
    raw = su(f'dd if={NODE} bs=4096 skip={UEFI_LOG_BLOCK} count=1 2>/dev/null', binary=True)
    if raw[:4] != b'TBUL':
        sys.exit('no UEFI log (TBUL) in mrdump')
    _, ver, seq, ms, length, writes, errors, ticks = struct.unpack_from('>8I', raw)
    text = su(f'dd if={NODE} bs=4096 skip={UEFI_LOG_BLOCK + 1} count={(length + 4095) // 4096} 2>/dev/null',
              binary=True)[:length]
    out.mkdir(parents=True, exist_ok=True)
    (out / 'uefi.log').write_bytes(text)
    print(f'uefi log seq={seq} at {ms / 1000:.1f}s bytes={length} ufs-writes={writes} errors={errors} '
          f'ticks={ticks} -> {out / "uefi.log"}')


KLOG_SLOTS = (64000, 64009)   # Tb375fcDiag.c (UniXNU-tb375fc package): "TBKL" header + 8 text blocks


def kernel_log(out):
    """Newest valid TBKL slot: magic, version 1, header CRC (bytes 0..59), text CRC."""
    import zlib
    best = None
    for block in KLOG_SLOTS:
        raw = su(f'dd if={NODE} bs=4096 skip={block} count=9 2>/dev/null', binary=True)
        if len(raw) < 4096 or raw[:4] != b'TBKL':
            # --clear zeroes the text blocks too: text without a header means a flush that never committed
            body = raw[4096:].rstrip(b'\0')
            print(f'kernel log slot {block}: empty' + (f' (uncommitted text {len(body)} bytes)' if body else ''))
            if body:
                out.mkdir(parents=True, exist_ok=True)
                (out / f'kernel-uncommitted-{block}.log').write_bytes(body)
            continue
        w = struct.unpack_from('>16I', raw)
        length = w[4]
        if w[1] != 1 or zlib.crc32(raw[:60]) != w[15] or length > 32768 or zlib.crc32(raw[4096:4096 + length]) != w[5]:
            print(f'kernel log slot {block}: invalid (version={w[1]} bytes={length})')
            continue
        rec = dict(block=block, seq=w[2], ms=w[3], length=length, flags=w[6], writes=w[7], errors=w[8],
                   dropped=w[9], total=w[10] | w[11] << 32, boot=w[12] | w[13] << 32, last_error=w[14],
                   text=raw[4096:4096 + length])
        print(f'kernel log slot {block}: seq={rec["seq"]} at {rec["ms"] / 1000:.1f}s bytes={length} '
              f'flags={rec["flags"]:#x} writes={rec["writes"]} errors={rec["errors"]} dropped={rec["dropped"]} '
              f'total={rec["total"]} boot={rec["boot"]:#x} last_error={rec["last_error"]}')
        if best is None or (rec['boot'] == best['boot'] and (rec['seq'] - best['seq']) % (1 << 32) < (1 << 31)):
            best = rec
    if best is None:
        print('no kernel log (TBKL) in mrdump')
        return
    out.mkdir(parents=True, exist_ok=True)
    (out / 'kernel.log').write_bytes(best['text'])
    print(f'kernel log seq={best["seq"]} panic={best["flags"] & 1} -> {out / "kernel.log"}')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out', nargs='?', type=Path)
    ap.add_argument('--clear', action='store_true')
    ap.add_argument('--all', action='store_true')
    ap.add_argument('--uefi-log', action='store_true', help='also save the Tb375fcDiagDxe log (TBUL)')
    ap.add_argument('--kernel-log', action='store_true', help='also save the kernel recorder log (TBKL)')
    ap.add_argument('--order', default='BGRX', help='PIL raw mode of the framebuffer bytes')
    a = ap.parse_args()
    su('sync; echo 3 > /proc/sys/vm/drop_caches')   # XNU wrote under Android's block cache
    real = su(f'readlink -f {NODE}').strip()
    if real != EXPECT:
        sys.exit(f'{NODE} -> {real}, expected {EXPECT}')
    if a.clear:
        # both writers use the 5291-block pitch for full frames; clear those slots and the UEFI log
        sb = probe_slot_blocks() or 5291
        seeks = sorted({s * sb for s in range(MRD_BLOCKS // sb)} | {s * 5291 for s in range(12)} | {UEFI_LOG_BLOCK}
                       | set(range(KLOG_SLOTS[0], KLOG_SLOTS[1] + 9)))   # kernel log headers AND text
        su(' ; '.join(f'dd if=/dev/zero of={NODE} bs=4096 seek={k} count=1 conv=notrunc 2>/dev/null' for k in seeks)
           + ' ; sync')
        print(f'cleared {len(seeks)} header block(s)')
        return
    if a.kernel_log:
        if not a.out:
            ap.error('OUTDIR required')
        kernel_log(a.out)
        if not a.uefi_log and not probe_slot_blocks():
            return
    if a.uefi_log:
        if not a.out:
            ap.error('OUTDIR required')
        uefi_log(a.out)
        if not probe_slot_blocks():
            return
    if not a.out:
        ap.error('OUTDIR required')
    sb = probe_slot_blocks()
    if not sb:
        sys.exit('no screenshot in slot 0 (tbshot not set, or no shot written)')
    hs = sorted(headers(sb), key=lambda h: h['seq'])
    if not hs:
        sys.exit('no valid slot')
    from PIL import Image
    a.out.mkdir(parents=True, exist_ok=True)
    thumbs = []
    for h in (hs if a.all else hs[-1:]):
        su(f'dd if={NODE} of={TMP} bs=4096 skip={h["slot"] * sb + 1} count={h["blocks"]} 2>/dev/null')
        raw = a.out / f'shot-{h["seq"]:04d}.raw'
        subprocess.run(['adb', '-s', SERIAL, 'pull', TMP, str(raw)], check=True, capture_output=True)
        su(f'rm -f {TMP}')
        data = raw.read_bytes()
        img = Image.frombuffer('RGB', (h['width'], h['height']), data, 'raw', a.order, h['stride'], 1)
        png = a.out / f'shot-{h["seq"]:04d}.png'
        img.save(png)
        img.resize((h['width'] // 4, h['height'] // 4)).save(a.out / f'shot-{h["seq"]:04d}-quarter.png')
        raw.unlink()
        thumbs.append((f'#{h["seq"]} {h["uptime_ms"] / 1000:.0f}s' + (f' tag {h["tag"]}' if h['tag'] else ''), img.resize((368, 368 * h['height'] // h['width']))))
        print(f'seq={h["seq"]} tag={h["tag"]} uptime={h["uptime_ms"] / 1000:.1f}s {h["width"]}x{h["height"]} '
              f'write={h["write_ms"]}ms -> {png}')
    if len(thumbs) > 1:
        from PIL import ImageDraw
        w, th = thumbs[0][1].size
        cols, rows = 4, (len(thumbs) + 3) // 4
        sheet = Image.new('RGB', (cols * w, rows * (th + 18)), 'gray')
        draw = ImageDraw.Draw(sheet)
        for i, (label, im) in enumerate(thumbs):
            x, y = i % cols * w, i // cols * (th + 18)
            sheet.paste(im, (x, y + 18))
            draw.text((x + 4, y + 3), label, fill='white')
        sheet.save(a.out / 'sheet.png')
        print(f'contact sheet -> {a.out / "sheet.png"}')


if __name__ == '__main__':
    main()
