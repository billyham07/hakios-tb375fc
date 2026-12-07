#!/usr/bin/env python3
"""M2a host-only build: fixed read-only BSD disk, real userland/QEMU checks.

Never connects to adb/fastboot. Uses the existing host build lock. Keeps the
selected M2a .config active and saves the previous one in the new output dir.
"""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
TREE = ROOT / 'work/sources/hakios-xnu-kernel'
XNU = TREE / 'xnu-src/xnu-8796.121.2'
DEVICE = ROOT / 'devices/tb375fc'


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require(ok, message):
    if not ok:
        raise ValueError(message)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--jobs', type=int, default=8)
    args = ap.parse_args()
    require(1 <= args.jobs <= 32, 'jobs must be 1..32')
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    os.environ.setdefault('THEOS', str(ROOT / 'work/toolchains/theos'))
    os.environ['PATH'] = str(ROOT / 'work/toolchains/bin') + os.pathsep + os.environ['PATH']
    result = {'scope': 'Host/offline/QEMU only; no device operations; M2a hardware acceptance pending',
              'passed': False, 'checks': {}}
    lock = (ROOT / 'work/tb375fc-host-build.lock').open('a')

    def run(name, cmd, cwd=ROOT):
        with (out / (name + '.log')).open('wb') as log:
            p = subprocess.run([str(x) for x in cmd], cwd=cwd, stdout=log, stderr=subprocess.STDOUT)
        require(p.returncode == 0, f'{name} failed ({p.returncode}); see {out / (name + ".log")}')
        return (out / (name + '.log')).read_text(errors='replace').strip()

    def check(name, ok):
        result['checks'][name] = bool(ok)
        require(ok, name)

    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        run('kernel-status-before', ['git', 'status', '--short'], TREE)
        run('xnu-status-before', ['git', 'status', '--short'], XNU)
        profile = json.loads((DEVICE / 'platform.json').read_text())
        fdt = ROOT / profile['fdt']['path']
        check('exact_fdt', sha(fdt) == profile['fdt']['sha256'])
        # Only these reviewed sources gain an explicit opt-in M2a path; do not
        # silently refresh the legacy hardware/return baseline hashes.
        changed = {'stage0/ufs_ro.c', 'stage0/xnu_boot.c'}
        for path, expected in profile['validated_stage0'].items():
            if path not in changed:
                check('unchanged_' + path, sha(ROOT / path) == expected)
        for i, resource in enumerate(profile['resources']):
            actual = run(f'fdt-{i}', ['fdtget', '-t', 'x', fdt, resource['node'], 'reg'])
            check(f'fdt_resource_{i}', [int(v, 16) for v in actual.split()] == [int(v, 16) for v in resource['reg']])
        run('read-policy-build', ['clang', '-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
            ROOT/'stage0/stage0.c', ROOT/'stage0/ufs_ro.c', ROOT/'stage0/ufs_ro_host_test.c', '-o', out/'read-policy'])
        run('read-policy', [out/'read-policy'])
        patch = DEVICE / 'patches/m2a-bsd-init.patch'
        reverse = subprocess.run(['git', 'apply', '--reverse', '--check', str(patch)], cwd=XNU, capture_output=True)
        if reverse.returncode:
            run('patch-check', ['git', 'apply', '--check', patch], XNU)
            run('patch-apply', ['git', 'apply', patch], XNU)
        for name, source in {'tb375fc-ufs-ro.inc': ROOT/'stage0/ufs_ro.c', 'ufs_ro.h': ROOT/'stage0/ufs_ro.h'}.items():
            link = XNU/'bsd/dev'/name
            if link.exists() or link.is_symlink():
                require(link.is_symlink() and link.resolve() == source, f'refusing to replace {link}')
            else:
                link.symlink_to(os.path.relpath(source, link.parent))
        config = out/'tb375fc-m2a.config'
        run('defconfig', [sys.executable, TREE/'tools/hakios-config.py', 'defconfig', 'tb375fc_m2a', '-o', config], TREE)
        run('config-check', [sys.executable, TREE/'tools/hakios-config.py', 'check', '--config', config], TREE)
        active = TREE/'.config'
        if active.exists():
            shutil.copy2(active, out/'previous.config')
        shutil.copy2(config, active)
        run('kernel-build', ['make', 'SHELL=/bin/bash', 'kernel', f'JOBS={args.jobs}'], TREE)
        header = (XNU/'bsd/dev/hakios.drivers.h').read_text()
        check('only_bounded_ufs_driver', '#define HAKIOS_DRIVERS_COUNT    1' in header and '"tb375fc_ufs_ro"' in header)
        shutil.copy2(TREE/'hakios-kernel', out/'hakios-kernel')
        run('m2a-hello-build', ['bash', '-c', '. ./xnu-env.sh && xnu-clang -arch arm64 -Os -static -nostdlib '
            '-ffreestanding -fno-stack-protector -fno-builtin -Wall -Werror -Wl,-e,_start '
            f'-Wl,-pagezero_size,0x100000000 -o "{out}/hello" "{DEVICE}/tests/m2a-hello.c"'], TREE)
        run('payload', [sys.executable, TREE/'xnuloader/mkpayload.py', '-o', out/'payload.bin',
            'kernel='+str(out/'hakios-kernel'), 'ramdisk='+str(out/'hello'), '--cmdline', 'cpus=1 hello_wait=120'], TREE)
        os.environ['IPADOS_XNU_PAYLOAD'] = str(out/'payload.bin')
        run('offline-stage0', [sys.executable, ROOT/'bin/ipados-stage0-build.py', '--variant',
            'ufs-link-reset-read-m1b', '--xnu-checkpoint', '0', '--xnu-rtclock', '--xnu-ufs-ro', '--out', out/'offline-stage0'])
        offline = json.loads((out/'offline-stage0/result.json').read_text())
        check('offline_stage0', offline['passed'])
        result['candidate'] = {'path': offline['boot_candidate'], 'sha256': offline['boot_candidate_sha256'],
                               'deployment_approved': False}
        run('qemu-m2a', [sys.executable, ROOT/'bin/ipados-ufs-m1b-qemu-check.py', '--checkpoint', '0',
            '--rtclock', '--xnu-ufs-ro', '--out', out/'qemu-m2a'])
        check('qemu_m2a', json.loads((out/'qemu-m2a/result.json').read_text())['passed'])
        # No new IRQ/GIC contract; one no-handoff regression verifies the M2a
        # driver remains dormant without an explicit stage0 property.
        baseline_hello = ROOT/'work/artifacts/tb375fc-minimal-20261107-1/hello'
        run('nohandoff-payload', [sys.executable, TREE/'xnuloader/mkpayload.py', '-o', out/'nohandoff-payload.bin',
            'kernel='+str(out/'hakios-kernel'), 'ramdisk='+str(baseline_hello), '--cmdline', 'cpus=1 hello_wait=120'], TREE)
        os.environ['IPADOS_XNU_PAYLOAD'] = str(out/'nohandoff-payload.bin')
        run('qemu-legacy', [sys.executable, ROOT/'bin/ipados-ufs-m1b-qemu-check.py', '--checkpoint', '0',
            '--rtclock', '--out', out/'qemu-legacy'])
        legacy = json.loads((out/'qemu-legacy/result.json').read_text())
        check('qemu_legacy', legacy['passed'])
        check('driver_dormant_without_handoff', 'tb375fc-ufs-ro:' not in legacy['probe']['m1a_tail']['log_text'])
        result['artifacts'] = {p: sha(out/p) for p in ('hakios-kernel', 'hello', 'payload.bin')}
        sources = ['stage0/ufs_ro.c', 'stage0/ufs_ro.h', 'stage0/xnu_boot.c', 'stage0/xnu_boot.h',
            'devices/tb375fc/drivers/storage/hakios.tb375fc_ufs_ro.c', 'devices/tb375fc/tests/m2a-hello.c',
            'devices/tb375fc/patches/m2a-bsd-init.patch', 'bin/ipados-tb375fc-m2a-build.py',
            'bin/ipados-stage0-build.py', 'bin/ipados-ufs-m1b-qemu-check.py',
            'devices/tb375fc/configs/tb375fc_m2a_defconfig', 'devices/tb375fc/drivers/storage/conf']
        result['sources'] = {p: sha(ROOT/p) for p in sources}
        check('selected_config_still_active', sha(active) == sha(config))
        run('kernel-status-after', ['git', 'status', '--short'], TREE)
        run('xnu-status-after', ['git', 'status', '--short'], XNU)
        result['passed'] = all(result['checks'].values())
    except Exception as error:
        result['error'] = str(error)
        raise
    finally:
        (out/'result.json').write_text(json.dumps(result, indent=2)+'\n')
        print(json.dumps(result, indent=2))
        lock.close()


if __name__ == '__main__':
    os.umask(0o077)
    main()
