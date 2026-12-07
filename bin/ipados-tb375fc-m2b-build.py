#!/usr/bin/env python3
"""M2b host build only: single-key XNU event driver, policy tests, QEMU isolation.

No adb/fastboot. QEMU explicitly skips physical keypad MMIO and cannot accept
physical input. The offline candidate is NOT deployment authorization.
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


def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()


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
    os.environ.setdefault('THEOS', str(ROOT/'work/toolchains/theos'))
    os.environ['PATH'] = str(ROOT/'work/toolchains/bin') + os.pathsep + os.environ['PATH']
    result = {'scope': 'host/offline/QEMU only; physical key and recovery NOT accepted',
              'passed': False, 'checks': {}, 'device_authorized': False}
    lock = (ROOT/'work/tb375fc-host-build.lock').open('a')

    def run(name, cmd, cwd=ROOT):
        with (out/(name+'.log')).open('wb') as log:
            p = subprocess.run([str(x) for x in cmd], cwd=cwd, stdout=log, stderr=subprocess.STDOUT)
        require(p.returncode == 0, f'{name} failed ({p.returncode}); see {out/(name+".log")}')
        return (out/(name+'.log')).read_text(errors='replace').strip()

    def check(name, ok):
        result['checks'][name] = bool(ok)
        require(ok, name)

    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        run('kernel-status-before', ['git', 'status', '--short'], TREE)
        run('xnu-status-before', ['git', 'status', '--short'], XNU)
        profile = json.loads((DEVICE/'platform.json').read_text())
        fdt = ROOT/profile['fdt']['path']
        check('exact_fdt', sha(fdt) == profile['fdt']['sha256'])
        for path, expected in profile['validated_stage0'].items():
            if path not in ('stage0/gic_return.c', 'stage0/xnu_boot.c'):
                check('unchanged_'+path, sha(ROOT/path) == expected)
        node = '/soc/kp@1c00e000'
        for name, want in {'reg': [0,0x1c00e000,0,0x1000], 'interrupts': [0,138,1,0],
                           'mediatek,hw-map-num': [72]}.items():
            values = run('fdt-'+name.replace(',','-'), ['fdtget','-t','x',fdt,node,name])
            check('key_'+name, [int(v,16) for v in values.split()] == want)
        values = run('fdt-map', ['fdtget','-t','x',fdt,node,'mediatek,hw-init-map'])
        mapping = [int(v,16) for v in values.split()]
        check('volume_down_bit0', len(mapping) == 72 and mapping[0] == 114)
        check('compatible', run('fdt-compatible', ['fdtget',fdt,node,'compatible']) == 'mediatek,kp')
        check('enabled', run('fdt-status', ['fdtget',fdt,node,'status']) == 'okay')
        run('policy-build', ['clang','-O2','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',
                            DEVICE/'tests/m2b-key-test.c','-o',out/'key-policy'])
        run('policy', [out/'key-policy'])
        patch = DEVICE/'patches/m2b-bsd-init.patch'
        reverse = subprocess.run(['git','apply','--reverse','--check',str(patch)],cwd=XNU,capture_output=True)
        if reverse.returncode:
            run('patch-check',['git','apply','--check',patch],XNU)
            run('patch-apply',['git','apply',patch],XNU)
        header = DEVICE/'drivers/input/tb375fc_key.h'
        link = XNU/'bsd/dev/tb375fc_key.h'
        if link.exists() or link.is_symlink():
            require(link.is_symlink() and link.resolve() == header, f'refusing to replace {link}')
        else:
            link.symlink_to(os.path.relpath(header,link.parent))
        config = out/'tb375fc-m2b.config'
        run('defconfig',[sys.executable,TREE/'tools/hakios-config.py','defconfig','tb375fc_m2b','-o',config],TREE)
        run('config-check',[sys.executable,TREE/'tools/hakios-config.py','check','--config',config],TREE)
        active = TREE/'.config'
        if active.exists():
            shutil.copy2(active,out/'previous.config')
        shutil.copy2(config,active)
        run('kernel-build',['make','SHELL=/bin/bash','kernel',f'JOBS={args.jobs}'],TREE)
        drivers = (XNU/'bsd/dev/hakios.drivers.h').read_text()
        check('only_single_key_driver', '#define HAKIOS_DRIVERS_COUNT    1' in drivers and '"tb375fc_key"' in drivers)
        shutil.copy2(TREE/'hakios-kernel',out/'hakios-kernel')
        run('hello-build',['bash','-c','. ./xnu-env.sh && xnu-clang -arch arm64 -Os -static -nostdlib '
            '-ffreestanding -fno-stack-protector -fno-builtin -Wall -Werror -Wl,-e,_start '
            f'-Wl,-pagezero_size,0x100000000 -o "{out}/hello" "{DEVICE}/tests/m2b-hello.c"'],TREE)
        run('payload',[sys.executable,TREE/'xnuloader/mkpayload.py','-o',out/'payload.bin',
            'kernel='+str(out/'hakios-kernel'),'ramdisk='+str(out/'hello'),'--cmdline','cpus=1 hello_wait=120'],TREE)
        os.environ['IPADOS_XNU_PAYLOAD'] = str(out/'payload.bin')
        run('offline-stage0',[sys.executable,ROOT/'bin/ipados-stage0-build.py','--variant',
            'ufs-link-reset-read-m1b','--xnu-checkpoint','0','--xnu-rtclock','--xnu-key','--out',out/'offline-stage0'])
        offline = json.loads((out/'offline-stage0/result.json').read_text())
        check('offline_stage0',offline['passed'])
        result['candidate'] = {'path':offline['boot_candidate'],'sha256':offline['boot_candidate_sha256'],
                               'deployment_approved':False, 'physical_input_verified':False}
        run('qemu-key-isolation',[sys.executable,ROOT/'bin/ipados-ufs-m1b-qemu-check.py','--checkpoint','0',
            '--rtclock','--xnu-key','--out',out/'qemu-key-isolation'])
        check('qemu_key_isolation',json.loads((out/'qemu-key-isolation/result.json').read_text())['passed'])
        run('qemu-nohandoff',[sys.executable,ROOT/'bin/ipados-ufs-m1b-qemu-check.py','--checkpoint','0',
            '--rtclock','--out',out/'qemu-nohandoff'])
        legacy = json.loads((out/'qemu-nohandoff/result.json').read_text())
        check('qemu_nohandoff',legacy['passed'])
        check('driver_dormant_nohandoff','tb375fc-key:' not in legacy['probe']['m1a_tail']['log_text'])
        # Shared stage0 files changed: replay the accepted M2a payload, not its build/config.
        os.environ['IPADOS_XNU_PAYLOAD'] = str(ROOT/'work/artifacts/tb375fc-m2a-20261107-6/payload.bin')
        run('qemu-m2a-regression',[sys.executable,ROOT/'bin/ipados-ufs-m1b-qemu-check.py','--checkpoint','0',
            '--rtclock','--xnu-ufs-ro','--out',out/'qemu-m2a-regression'])
        check('m2a_shared_stage0_regression',json.loads((out/'qemu-m2a-regression/result.json').read_text())['passed'])
        result['artifacts'] = {p:sha(out/p) for p in ('hakios-kernel','hello','payload.bin')}
        paths = ['stage0/gic_return.c','stage0/xnu_boot.c','stage0/key_ro.c',
            'bin/ipados-stage0-build.py','bin/ipados-ufs-m1b-qemu-check.py','bin/ipados-tb375fc-m2b-build.py',
            'devices/tb375fc/drivers/input/conf','devices/tb375fc/drivers/input/tb375fc_key.h',
            'devices/tb375fc/drivers/input/hakios.tb375fc_key.c','devices/tb375fc/tests/m2b-hello.c',
            'devices/tb375fc/tests/m2b-key-test.c','devices/tb375fc/patches/m2b-bsd-init.patch',
            'devices/tb375fc/configs/tb375fc_m2b_defconfig']
        result['sources'] = {p:sha(ROOT/p) for p in paths}
        check('selected_config_active',sha(active) == sha(config))
        run('xnu-status-after',['git','status','--short'],XNU)
        result['passed'] = all(result['checks'].values())
    except Exception as error:
        result['error'] = str(error)
        raise
    finally:
        (out/'result.json').write_text(json.dumps(result,indent=2)+'\n')
        print(json.dumps(result,indent=2))
        lock.close()


if __name__ == '__main__':
    os.umask(0o077)
    main()
