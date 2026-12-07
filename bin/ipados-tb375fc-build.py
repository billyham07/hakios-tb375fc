#!/usr/bin/env python3
"""Host-only TB375FC defconfig, kernel, offline stage0 and QEMU return checks.

No adb/fastboot or device operations. Requires the remote build workspace.
The device layer is linked into the pinned kernel repository without upgrading it.
"""
import argparse
import fcntl
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
TREE = ROOT / 'work/sources/hakios-xnu-kernel'
DEVICE = ROOT / 'devices/tb375fc'


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require(ok, message):
    if not ok:
        raise ValueError(message)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--out', type=Path, required=True, help='new host evidence/output directory')
    ap.add_argument('--jobs', type=int, default=8)
    ap.add_argument('--check-only', action='store_true', help='validate/map configuration, no kernel build or active .config change')
    args = ap.parse_args()
    require(1 <= args.jobs <= 32, 'jobs must be 1..32')
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    os.environ.setdefault('THEOS', str(ROOT / 'work/toolchains/theos'))
    os.environ['PATH'] = str(ROOT / 'work/toolchains/bin') + os.pathsep + os.environ['PATH']
    result = {'scope': 'Host build/offline/QEMU only; no device writes or reboot; not new hardware validation',
              'check_only': args.check_only, 'checks': {}, 'passed': False}

    def run(name, command, cwd=ROOT):
        p = subprocess.run([str(x) for x in command], cwd=cwd, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT)
        (out / (name + '.log')).write_bytes(p.stdout)
        require(p.returncode == 0, f'{name} failed ({p.returncode}); see {out / (name + ".log")}')
        return p.stdout.decode(errors='replace').strip()

    def check(name, ok):
        result['checks'][name] = bool(ok)
        require(ok, name)

    lock = (ROOT / 'work/tb375fc-host-build.lock').open('a')
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        profile = json.loads((DEVICE / 'platform.json').read_text())
        result['platform'] = profile
        check('single_cpu_identity', (profile['device'], profile['soc'], profile['cpus']) == ('tb375fc', 'mt6897', 1))
        check('unchanged_return_contract', profile['contract'] == {
            'kernel_machine': 'BCM2837', 'stage0_variant': 'ufs-link-reset-read-m1b',
            'checkpoint': 0, 'rtclock': True, 'return_after_seconds': 8, 'root': 'RAMDisk',
            'display': False, 'input': False, 'xnu_block_device': False, 'smp': False})
        fdt = ROOT / profile['fdt']['path']
        check('exact_fdt', digest(fdt) == profile['fdt']['sha256'])
        for i, resource in enumerate(profile['resources']):
            words = run(f'fdt-reg-{i}', ['fdtget', '-t', 'x', fdt, resource['node'], 'reg']).split()
            check(f'fdt_resource_{i}', [int(v, 16) for v in words] == [int(v, 16) for v in resource['reg']])
            if 'compatible' in resource:
                compatible = run(f'fdt-compatible-{i}', ['fdtget', '-t', 's', fdt, resource['node'], 'compatible'])
                check(f'fdt_compatible_{i}', resource['compatible'] in compatible.split())
        for path, expected in profile['validated_stage0'].items():
            check('validated_' + path, digest(ROOT / path) == expected)
        ufs = (ROOT / 'stage0/ufs_ro.h').read_text()
        for symbol, value in profile['ufs'].items():
            match = re.search(r'^#define ' + re.escape(symbol) + r' (\d+)u$', ufs, re.M)
            check(symbol, bool(match) and int(match[1]) == value)
        geometry_spec = importlib.util.spec_from_file_location('misc_request', ROOT / 'bin/ipados-misc-request.py')
        geometry_module = importlib.util.module_from_spec(geometry_spec)
        geometry_spec.loader.exec_module(geometry_module)
        result['misc_geometry'] = geometry_module.layout(profile)
        check('misc_tail_64k', result['misc_geometry']['tail_bytes'] == 65536)
        check('misc_partition_relative_lba112', result['misc_geometry']['request_partition_lba'] == 112)
        run('kernel-git-status-before', ['git', 'status', '--short'], TREE)
        run('xnu-git-status-before', ['git', 'status', '--short'], TREE / 'xnu-src/xnu-8796.121.2')
        run('kernel-head', ['git', 'rev-parse', 'HEAD'], TREE)
        link = TREE / 'devices/tb375fc'
        if link.is_symlink() or link.exists():
            require(link.is_symlink() and link.resolve() == DEVICE, f'refusing to replace {link}')
        else:
            link.symlink_to(os.path.relpath(DEVICE, link.parent), target_is_directory=True)
        run('device-layer', [sys.executable, TREE / 'tools/hakios-device.py', 'check', 'tb375fc'], TREE)
        config = out / 'tb375fc.config'
        run('defconfig', [sys.executable, TREE / 'tools/hakios-config.py', 'defconfig', 'tb375fc', '-o', config], TREE)
        run('config-check', [sys.executable, TREE / 'tools/hakios-config.py', 'check', '--config', config], TREE)
        spec = importlib.util.spec_from_file_location('hakios_config', TREE / 'tools/hakios-config.py')
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        values = module.load(str(config))
        check('no_optional_drivers', not any(module.drivers_built(values).values()))
        identity = {k: module.typed(k, values[k]) for k in ('DEVICE', 'SOC', 'CPUS', 'FIRMWARE')}
        check('config_identity', identity == {'DEVICE': 'tb375fc', 'SOC': 'mt6897', 'CPUS': 1, 'FIRMWARE': 'none'})
        cmdline = run('bootargs', [sys.executable, TREE / 'tools/hakios-config.py', 'args', '--config', config], TREE)
        check('only_single_cpu_bootarg', cmdline == 'cpus=1')
        result['config_sha256'] = digest(config)
        if not args.check_only:
            active = TREE / '.config'
            prior = digest(active) if active.exists() else None
            if prior:
                shutil.copy2(active, out / 'previous.config')
            check('active_config_not_concurrently_changed', (digest(active) if active.exists() else None) == prior)
            shutil.copy2(config, active)
            result['previous_config_sha256'] = prior
            run('kernel-build', ['make', 'SHELL=/bin/bash', 'kernel', 'hello', f'JOBS={args.jobs}'], TREE)
            header = (TREE / 'xnu-src/xnu-8796.121.2/bsd/dev/hakios.drivers.h').read_text()
            check('built_no_optional_drivers', '#define HAKIOS_DRIVERS_COUNT    0' in header)
            shutil.copy2(TREE / 'hakios-kernel', out / 'hakios-kernel')
            shutil.copy2(TREE / 'userland/hello', out / 'hello')
            run('payload', [sys.executable, TREE / 'xnuloader/mkpayload.py', '-o', out / 'payload.bin',
                            'kernel=' + str(out / 'hakios-kernel'), 'ramdisk=' + str(out / 'hello'),
                            '--cmdline', cmdline + ' hello_wait=120'], TREE)
            os.environ['IPADOS_XNU_PAYLOAD'] = str(out / 'payload.bin')
            run('offline-stage0', [sys.executable, ROOT / 'bin/ipados-stage0-build.py',
                                  '--variant', 'ufs-link-reset-read-m1b', '--xnu-checkpoint', '0',
                                  '--xnu-rtclock', '--out', out / 'offline-stage0'])
            check('offline_stage0', json.loads((out / 'offline-stage0/result.json').read_text())['passed'])
            for checkpoint in (0, 21, 51):
                dest = out / f'qemu-cp{checkpoint}'
                command = [sys.executable, ROOT / 'bin/ipados-ufs-m1b-qemu-check.py',
                           '--checkpoint', checkpoint, '--out', dest]
                if checkpoint == 0:
                    command.append('--rtclock')
                run(f'qemu-cp{checkpoint}', command)
                check(f'qemu_cp{checkpoint}', json.loads((dest / 'result.json').read_text())['passed'])
            check('selected_config_still_active', digest(active) == digest(config))
            result['artifacts'] = {p: digest(out / p) for p in ('hakios-kernel', 'hello', 'payload.bin')}
            run('kernel-git-status-after', ['git', 'status', '--short'], TREE)
            run('xnu-git-status-after', ['git', 'status', '--short'], TREE / 'xnu-src/xnu-8796.121.2')
        result['passed'] = all(result['checks'].values())
    except Exception as error:
        result['error'] = str(error)
        raise
    finally:
        (out / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
        print(json.dumps(result, indent=2))
        lock.close()


if __name__ == '__main__':
    os.umask(0o077)
    main()
