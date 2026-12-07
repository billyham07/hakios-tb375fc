#!/usr/bin/env python3
"""M2c host-only: build an Apple-free read-only APFS root and boot real PID1.

No adb/fastboot, GPT scanning, new UFS ranges or physical input. Reuses the
current APFS implementation, stage0 RAMDisk handoff and bounded timer return.
Outputs must be new directories. Keeps M2c active, saves the previous config.
"""
import argparse
import fcntl
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
TREE = ROOT / 'work/sources/hakios-xnu-kernel'
XNU = TREE / 'xnu-src/xnu-8796.121.2'
DEVICE = ROOT / 'devices/tb375fc'
MARKER = b'TB375FC M2c: Apple-free read-only APFS root\n'
PROOF = bytes((i * 37 + (i >> 8) + 11) % 256 for i in range(65537))
LINK = '/usr/share/tb375fc/proof.bin'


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
    result = {'scope': 'M2c RAM-backed APFS root preparation, host/offline/QEMU only',
              'passed': False, 'physical_root_verified': False, 'device_operations': 0,
              'ufs_root': False, 'iomedia_published': False, 'checks': {}}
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
        result['kernel_reference'] = run('kernel-reference', ['git', 'rev-parse', 'HEAD'], TREE)
        # Record, do not silently bless current M2b shared changes as physical
        # baseline. M2c never enables their key/ufs handoff macros or drivers.
        source_paths = [ROOT / p for p in (
            'stage0/gic_return.c', 'stage0/key_ro.c', 'stage0/ufs_ro.c', 'stage0/ufs_ro.h',
            'stage0/xnu_boot.c', 'stage0/xnu_boot.h', 'bin/ipados-stage0-build.py',
            'bin/ipados-ufs-m1b-qemu-check.py', 'bin/ipados-tb375fc-m2c-build.py',
            'devices/tb375fc/tests/m2c-hello.c', 'devices/tb375fc/configs/tb375fc_m2c_defconfig',
            'devices/tb375fc/configs/tb375fc_defconfig', 'devices/tb375fc/platform.json')]
        source_paths += [TREE / p for p in ('tools/apfs/mkapfs.py', 'tools/apfs/apfs.py',
            'xnuloader/mkpayload.py', 'configs/common_defconfig', 'profiles/open.config') if (TREE / p).is_file()]
        source_paths += [XNU / p for p in ('bsd/miscfs/apfs/apfs_vfsops.c',
            'bsd/vfs/vfs_conf.c', 'iokit/bsddev/IOKitBSDInit.cpp', 'bsd/kern/bsd_init.c')]
        result['sources'] = {str(p.relative_to(ROOT)): sha(p) for p in source_paths}
        profile = json.loads((DEVICE / 'platform.json').read_text())
        fdt = ROOT / profile['fdt']['path']
        check('exact_fdt', sha(fdt) == profile['fdt']['sha256'])
        for i, resource in enumerate(profile['resources']):
            actual = run(f'fdt-{i}', ['fdtget', '-t', 'x', fdt, resource['node'], 'reg'])
            check(f'fdt_resource_{i}', [int(v, 16) for v in actual.split()] == [int(v, 16) for v in resource['reg']])
        config = out / 'tb375fc-m2c.config'
        run('defconfig', [sys.executable, TREE / 'tools/hakios-config.py', 'defconfig', 'tb375fc_m2c', '-o', config], TREE)
        run('config-check', [sys.executable, TREE / 'tools/hakios-config.py', 'check', '--config', config], TREE)
        active = TREE / '.config'
        if active.exists():
            shutil.copy2(active, out / 'previous.config')
        shutil.copy2(config, active)
        run('kernel-build', ['make', 'SHELL=/bin/bash', 'kernel', f'JOBS={args.jobs}'], TREE)
        header = (XNU / 'bsd/dev/hakios.drivers.h').read_text()
        check('no_optional_drivers', '#define HAKIOS_DRIVERS_COUNT    0' in header)
        shutil.copy2(TREE / 'hakios-kernel', out / 'hakios-kernel')
        run('pid1-build', ['bash', '-c', '. ./xnu-env.sh && xnu-clang -arch arm64 -Os -static -nostdlib '
            '-ffreestanding -fno-stack-protector -fno-builtin -Wall -Wextra -Werror -Wl,-e,_start '
            f'-Wl,-pagezero_size,0x100000000 -o "{out}/hello" "{DEVICE}/tests/m2c-hello.c"'], TREE)
        root = out / 'root-tree'
        for name in ('dev', 'sbin', 'etc', 'usr/share/tb375fc'):
            (root / name).mkdir(parents=True, exist_ok=True)
        shutil.copy2(out / 'hello', root / 'sbin/launchd')
        (root / 'sbin/launchd').chmod(0o755)
        (root / 'etc/m2c-root.txt').write_bytes(MARKER)
        (root / 'usr/share/tb375fc/proof.bin').write_bytes(PROOF)
        (root / 'etc/m2c-root.txt').chmod(0o444)
        (root / 'usr/share/tb375fc/proof.bin').chmod(0o444)
        (root / 'etc/m2c-proof').symlink_to(LINK)
        for p in [root] + [p for p in root.rglob('*') if p.is_dir()]:
            p.chmod(0o755)
        image = out / 'root.apfs'
        run('root-image', [sys.executable, TREE / 'tools/apfs/mkapfs.py', '-o', image, 'TB375FC-M2c=' + str(root)])
        check('bounded_root_image', 4096 <= image.stat().st_size <= 8 * 1024 * 1024 and image.stat().st_size % 4096 == 0)
        # Independent Python reader, not the generator: inode mode/owner, link
        # target, file contents and every traversed object's checksum.
        spec = importlib.util.spec_from_file_location('m2c_apfs_reader', TREE / 'tools/apfs/apfs.py')
        reader = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(reader)
        container = reader.Container(str(image))
        try:
            volume = reader.pick_volume(container, 'TB375FC-M2c')
            hits = list(reader.walk(volume, reader.ROOT_DIR_INO_NUM))
            check('image_exact_tree', {p for p, _, _, _ in hits} == {'/' + str(p.relative_to(root)) for p in root.rglob('*')})
            for path, _, inode_id, _ in hits:
                inode = volume.inode(inode_id)
                host = root / path.lstrip('/')
                check('image_metadata_' + path, inode.mode == host.lstat().st_mode and inode.owner == 0 and inode.group == 0)
                if host.is_symlink():
                    check('image_link_target', inode.symlink_target_bytes() == LINK.encode())
                elif host.is_file():
                    check('image_contents_' + path, inode.contents() == host.read_bytes())
            check('reader_checksums', container.blocks.cksum_checked > 0 and container.blocks.cksum_bad == 0)
        finally:
            container.close()
        # mkapfs seeds UUIDs with the image basename. A second new directory
        # with the same basename must reproduce the exact image.
        (out / 'repro').mkdir()
        run('root-image-repro', [sys.executable, TREE / 'tools/apfs/mkapfs.py', '-o', out / 'repro/root.apfs', 'TB375FC-M2c=' + str(root)])
        check('deterministic_image', sha(image) == sha(out / 'repro/root.apfs'))
        run('payload', [sys.executable, TREE / 'xnuloader/mkpayload.py', '-o', out / 'payload.bin',
            'kernel=' + str(out / 'hakios-kernel'), 'ramdisk=' + str(image), '--cmdline', 'cpus=1'], TREE)
        os.environ['IPADOS_XNU_PAYLOAD'] = str(out / 'payload.bin')
        run('qemu-root', [sys.executable, ROOT / 'bin/ipados-ufs-m1b-qemu-check.py', '--checkpoint', '0',
            '--rtclock', '--rootfs-readonly', '--out', out / 'qemu-root'])
        check('qemu_readonly_root', json.loads((out / 'qemu-root/result.json').read_text())['passed'])
        run('offline-stage0', [sys.executable, ROOT / 'bin/ipados-stage0-build.py', '--variant',
            'ufs-link-reset-read-m1b', '--xnu-checkpoint', '0', '--xnu-rtclock', '--out', out / 'offline-stage0'])
        offline = json.loads((out / 'offline-stage0/result.json').read_text())
        check('offline_stage0', offline['passed'])
        result['candidate'] = {'path': offline['boot_candidate'], 'sha256': offline['boot_candidate_sha256'],
                               'deployment_approved': False, 'physical_root_verified': False}
        result['artifacts'] = {p: sha(out / p) for p in ('hakios-kernel', 'hello', 'root.apfs', 'payload.bin')}
        result['root_image'] = {'filesystem': 'apfs', 'volume': 'TB375FC-M2c', 'root_device': 'md0',
                                'size_bytes': image.stat().st_size, 'apple_userland': False,
                                'proof_sha256': hashlib.sha256(PROOF).hexdigest()}
        check('selected_config_active', sha(active) == sha(config))
        check('inputs_unchanged_during_build', result['sources'] == {str(p.relative_to(ROOT)): sha(p) for p in source_paths})
        run('xnu-status-after', ['git', 'status', '--short'], XNU)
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
