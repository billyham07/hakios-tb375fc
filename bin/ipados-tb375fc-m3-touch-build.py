#!/usr/bin/env python3
"""M3 touch: XNU /dev/tbtouch0 (NT36532 events) with an APFS RAM root whose PID1 prints touches.

stage0 (--touch) identifies the IC and downloads /vendor/firmware/novatek_ts_fw_boe.bin (payload
entry "touchfw"), then hands over in /chosen/tb375fc-touch; the kernel driver's thread polls the events into
/dev/tbtouch0 and the digitizer IOHIDEventService (tbhidtest=1: an in-kernel client checks it).

    python3 bin/ipados-tb375fc-m3-touch-build.py --out work/artifacts/<new>
"""
import argparse, json, os, shutil, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TREE = ROOT / 'work/sources/hakios-xnu-kernel'
XNU = TREE / 'xnu-src/xnu-8796.121.2'
DEVICE = ROOT / 'devices/tb375fc'
FW = ROOT / 'work/evidence/touch-fw/novatek_ts_fw_boe.bin'
HOOK_AFTER = '\t\thakios_audio_init();           /* /dev/hakios-audio */\n'
HOOK = ('#if HAKIOS_TB375FC_TOUCH\n\t\textern void tb375fc_touch_init(void);\n'
        '\t\ttb375fc_touch_init();          /* M3 NT36532 touch events (stage0 downloaded the firmware) */\n#endif\n')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--jobs', type=int, default=16)
    a = ap.parse_args()
    out = a.out.resolve(); out.mkdir(parents=True, exist_ok=False)

    def run(name, cmd, cwd=ROOT):
        with (out / (name + '.log')).open('w') as log:
            p = subprocess.run([str(x) for x in cmd], cwd=cwd, stdout=log, stderr=subprocess.STDOUT)
        if p.returncode:
            sys.exit(f'{name} failed ({p.returncode}); see {out / (name + ".log")}')

    # The shared touch driver links to the display viewport mapper even in standalone HID mode.
    framebuffer = XNU / 'iokit/Kernel/MiniIOMobileFramebuffer.cpp'
    for patch, marker in (('m3-framebuffer-late-map.patch', 'TB375FC late framebuffer map'),
                          ('m3-framebuffer-viewport.patch', 'tb375fc_framebuffer_map_touch')):
        if marker not in framebuffer.read_text():
            run('patch-' + Path(patch).stem, ['patch', '-p1', '-i', DEVICE / 'patches' / patch], XNU)
    # bsd_init hook, idempotent; never git checkout in this tree (uncommitted HakiOS overlay).
    bsd_init = XNU / 'bsd/kern/bsd_init.c'
    text = bsd_init.read_text()
    if 'tb375fc_touch_init' not in text:
        if text.count(HOOK_AFTER) != 1:
            sys.exit('bsd_init.c: hook anchor not found')
        bsd_init.write_text(text.replace(HOOK_AFTER, HOOK_AFTER + HOOK))
    for link, target in ((XNU / 'bsd/dev/tb375fc_touch.h', DEVICE / 'drivers/touch/tb375fc_touch.h'),
                         (XNU / 'iokit/Kernel/tb375fc_hid', DEVICE / 'drivers/touch/hid')):
        if not (link.exists() or link.is_symlink()):
            link.symlink_to(os.path.relpath(target, link.parent))
    config = out / 'tb375fc-m3-touch.config'
    run('defconfig', [sys.executable, TREE / 'tools/hakios-config.py', 'defconfig', 'tb375fc_m3_touch', '-o', config], TREE)
    shutil.copy2(config, TREE / '.config')
    run('kernel-build', ['make', 'SHELL=/bin/bash', 'kernel', f'JOBS={a.jobs}'], TREE)
    shutil.copy2(TREE / 'hakios-kernel', out / 'hakios-kernel')
    run('pid1-build', ['bash', '-c', '. ./xnu-env.sh && xnu-clang -arch arm64 -Os -static -nostdlib '
        '-ffreestanding -fno-stack-protector -fno-builtin -Wall -Werror -Wl,-e,_start '
        f'-Wl,-pagezero_size,0x100000000 -o "{out}/touch-hello" "{DEVICE}/tests/touch-hello.c"'], TREE)
    root = out / 'root-tree'
    for name in ('dev', 'sbin', 'etc'):
        (root / name).mkdir(parents=True, exist_ok=True)
    shutil.copy2(out / 'touch-hello', root / 'sbin/launchd')
    run('root-image', [sys.executable, TREE / 'tools/apfs/mkapfs.py', '-o', out / 'root.apfs', 'TB375FC-Touch=' + str(root)])
    run('payload', [sys.executable, TREE / 'xnuloader/mkpayload.py', '-o', out / 'payload.bin',
                    'kernel=' + str(out / 'hakios-kernel'), 'ramdisk=' + str(out / 'root.apfs'),
                    'touchfw=' + str(FW), '--cmdline', 'cpus=1 tbhidtest=1'], TREE)
    os.environ['IPADOS_XNU_PAYLOAD'] = str(out / 'payload.bin')
    run('offline-stage0', [sys.executable, ROOT / 'bin/ipados-stage0-build.py', '--variant', 'ufs-link-reset-read-m1b',
                           '--xnu-checkpoint', '0', '--xnu-rtclock', '--wdt', '30', '--touch', '--display-console',
                           '--out', out / 'offline-stage0'])
    r = json.loads((out / 'offline-stage0/result.json').read_text())
    print(json.dumps({'passed': r['passed'], 'candidate': r['boot_candidate']}, indent=2))


if __name__ == '__main__':
    main()
