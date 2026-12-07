#!/usr/bin/env python3
"""M3: XNU root on physical UFS, read-only.

The M2c APFS root image (PID1 = m2c-hello) is placed inside the boot_a candidate's zero
padding (LUN2 LBA 215808, 1024 blocks); the M2a UFS driver reads that window and
IOFindBSDRoot roots on it with rd=tbufs0. No ramdisk is passed.

--mrdump-big-mib N: a larger root in the mrdump partition instead (user-approved 2026-11-08):
the M2c tree with a rebuilt PID1 and an N MiB pattern file /usr/share/tb375fc/big.bin, which
PID1 samples across its whole length. Write it first with bin/tb375fc-mrdump-root.py <out>/root.apfs.

    python3 bin/ipados-tb375fc-m3-uroot-build.py --root-from work/artifacts/tb375fc-m2c-<dir> --out work/artifacts/<new>
"""
import argparse, json, os, shutil, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TREE = ROOT / 'work/sources/hakios-xnu-kernel'
XNU = TREE / 'xnu-src/xnu-8796.121.2'
DEVICE = ROOT / 'devices/tb375fc'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--root-from', type=Path, required=True, help='an M2c build dir with root.apfs')
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--jobs', type=int, default=16)
    ap.add_argument('--display-console', action='store_true')
    ap.add_argument('--mrdump-big-mib', type=int, default=0, metavar='N', help='root in mrdump with an N MiB file (1..240)')
    a = ap.parse_args()
    out = a.out.resolve(); out.mkdir(parents=True, exist_ok=False)
    root_img = (a.root_from / 'root.apfs').resolve()

    def run(name, cmd, cwd=ROOT):
        with (out / (name + '.log')).open('w') as log:
            p = subprocess.run([str(x) for x in cmd], cwd=cwd, stdout=log, stderr=subprocess.STDOUT)
        if p.returncode:
            sys.exit(f'{name} failed ({p.returncode}); see {out / (name + ".log")}')

    # Kernel tree hooks, applied once and idempotently (never git checkout in this tree:
    # it carries HakiOS's uncommitted overlay).
    m2a = DEVICE / 'patches/m2a-bsd-init.patch'
    if 'tb375fc_ufs_ro_init' not in (XNU / 'bsd/kern/bsd_init.c').read_text():
        run('m2a-patch', ['git', 'apply', m2a], XNU)
    # Applied or not, by what each patch adds (a later patch to the same file, m3-darwin-root, makes a
    # reverse dry run of the earlier one fail although it is in).
    for m3, path, mark in (('m3-ufs-root.patch', 'iokit/bsddev/IOKitBSDInit.cpp', 'tb375fc_ufs_ro_rootdev'),
                           ('m3-unsealed-root.patch', 'bsd/kern/bsd_init.c', 'continuing unsealed')):
        if mark not in (XNU / path).read_text():
            run('patch-' + Path(m3).stem, ['patch', '-p1', '-i', DEVICE / 'patches' / m3], XNU)
    for name, source in {'tb375fc-ufs-ro.inc': ROOT / 'stage0/ufs_ro.c', 'ufs_ro.h': ROOT / 'stage0/ufs_ro.h'}.items():
        link = XNU / 'bsd/dev' / name
        if not (link.exists() or link.is_symlink()):
            link.symlink_to(os.path.relpath(source, link.parent))
    config = out / 'tb375fc-m3-uroot.config'
    run('defconfig', [sys.executable, TREE / 'tools/hakios-config.py', 'defconfig', 'tb375fc_m3_uroot', '-o', config], TREE)
    shutil.copy2(config, TREE / '.config')
    run('kernel-build', ['make', 'SHELL=/bin/bash', 'kernel', f'JOBS={a.jobs}'], TREE)
    shutil.copy2(TREE / 'hakios-kernel', out / 'hakios-kernel')
    if a.mrdump_big_mib:
        if not 1 <= a.mrdump_big_mib <= 240:
            sys.exit('--mrdump-big-mib takes 1..240 (mrdump is 256 MiB)')
        run('pid1-build', ['bash', '-c', '. ./xnu-env.sh && xnu-clang -arch arm64 -Os -static -nostdlib '
            '-ffreestanding -fno-stack-protector -fno-builtin -Wall -Wextra -Werror -Wl,-e,_start '
            f'-Wl,-pagezero_size,0x100000000 -o "{out}/hello" "{DEVICE}/tests/m2c-hello.c"'], TREE)
        tree = out / 'root-tree'
        shutil.copytree(a.root_from / 'root-tree', tree, symlinks=True)
        shutil.copy2(out / 'hello', tree / 'sbin/launchd')
        # m2c-hello's pattern: byte p = p*37 + (p>>8) + 11 (mod 256), periodic every 64 KiB.
        period = bytes((p * 37 + (p >> 8) + 11) & 0xff for p in range(65536))
        big = tree / 'usr/share/tb375fc/big.bin'
        with big.open('wb') as f:
            for _ in range(a.mrdump_big_mib * 16):
                f.write(period)
        big.chmod(0o444)
        run('root-image', [sys.executable, TREE / 'tools/apfs/mkapfs.py', '-o', out / 'root.apfs', 'TB375FC-M3-big=' + str(tree)])
    else:
        shutil.copy2(root_img, out / 'root.apfs')
    run('payload', [sys.executable, TREE / 'xnuloader/mkpayload.py', '-o', out / 'payload.bin',
                    'kernel=' + str(out / 'hakios-kernel'), '--cmdline', 'cpus=1'], TREE)
    os.environ['IPADOS_XNU_PAYLOAD'] = str(out / 'payload.bin')
    stage0 = [sys.executable, ROOT / 'bin/ipados-stage0-build.py', '--variant', 'ufs-link-reset-read-m1b',
              '--xnu-checkpoint', '0', '--xnu-rtclock', '--xnu-ufs-ro', '--ufs-root-mrdump' if a.mrdump_big_mib else '--ufs-root', out / 'root.apfs',
              '--wdt', '30', '--out', out / 'offline-stage0']
    if a.display_console:
        stage0.append('--display-console')
    run('offline-stage0', stage0)
    r = json.loads((out / 'offline-stage0/result.json').read_text())
    print(json.dumps({'passed': r['passed'], 'candidate': r['boot_candidate'], 'ufs_root': r.get('ufs_root')}, indent=2))


if __name__ == '__main__':
    main()
