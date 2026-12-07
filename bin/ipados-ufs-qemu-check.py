#!/usr/bin/env python3
"""Host-only real QEMU UFS + stage0 + LOS integration; never uses adb/fastboot."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import zlib
import importlib.util

ROOT = Path(__file__).resolve().parent.parent

def run(argv, **kw):
    return subprocess.run([str(a) for a in argv], check=True, **kw)

def ent(name, mode, data=b'', rdev=(0, 0)):
    nb = name.encode() + b'\0'
    h = '070701' + ''.join('%08x' % v for v in
        [0, mode, 0, 0, 1, 0, len(data), 0, 0, *rdev, len(nb), 0])
    b = h.encode() + nb
    b += b'\0' * (-len(b) % 4) + data
    return b + b'\0' * (-len(b) % 4)

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--out', type=Path, required=True, help='new host output directory')
    args = ap.parse_args()
    out = args.out.resolve(); out.mkdir(parents=True, exist_ok=False)
    fixture = bytes((i * 37 + (i // 4096) * 19 + (i >> 8)) % 256 for i in range(1 << 20))
    disk = out / 'lun2.raw'; disk.write_bytes(fixture)
    disk_hash = hashlib.sha256(fixture).hexdigest()
    init = out / 'init'
    run(['clang', '--target=aarch64-linux-gnu', '-ffreestanding', '-fno-builtin',
         '-nostdlib', '-static', '-O2', '-fno-pic', '-fno-stack-protector',
         '-Wall', '-Werror', '-fuse-ld=lld', ROOT / 'stage0/qemu_init.c', '-o', init])
    cpio = out / 'initramfs.cpio'
    cpio.write_bytes(ent('dev', 0o40755) + ent('dev/console', 0o20600, rdev=(5, 1)) +
        ent('proc', 0o40755) + ent('sys', 0o40755) + ent('init', 0o100755, init.read_bytes()) +
        ent('TRAILER!!!', 0))
    results = {}
    for case, variant, lun, expected_status in [
        ('read', 'ufs-ro-qemu', 2, 0),
        ('missing-lun', 'ufs-ro-qemu', 1, 7),
        ('disabled', 'ufs-ro-qemu-disabled', 2, 2),
    ]:
        build = out / variant
        if not build.exists():
            with (out / (variant + '-build.log')).open('w') as log:
                run([sys.executable, ROOT / 'bin/ipados-stage0-build.py',
                     '--variant', variant, '--out', build], stdout=log, stderr=subprocess.STDOUT)
        logpath = out / (case + '-serial.log')
        cmd = ['qemu-system-aarch64', '-M', 'virt,virtualization=off,gic-version=3',
            '-cpu', 'max', '-smp', '1', '-m', '4096', '-nographic', '-no-reboot', '-nic', 'none',
            '-kernel', build / 'stage0-payload.Image.gz', '-initrd', cpio,
            '-append', 'console=ttyAMA0 earlycon=pl011,0x09000000 rdinit=/init panic=-1',
            '-drive', f'file={disk},if=none,id=lu,format=raw',
            '-device', 'ufs,id=ufs0,addr=01.0,mcq=off',
            '-device', f'ufs-lu,drive=lu,bus=ufs0,lun={lun}']
        with logpath.open('w') as log:
            try: rc = subprocess.run([str(a) for a in cmd], stdout=log, stderr=subprocess.STDOUT,
                                      timeout=180).returncode
            except subprocess.TimeoutExpired: rc = 124
        serial = logpath.read_text(errors='replace')
        m = re.search(r'/proc/device-tree/chosen/tb375fc,ufs-ro: ((?:[0-9a-f]{8} )+)', serial)
        words = [int(x, 16) for x in m.group(1).split()] if m else []
        checks = {'linux_powered_off': rc == 0 and 'reboot: Power down' in serial,
            'linux_el1': 'CPU: All CPU(s) started at EL1' in serial,
            'linux_at_load_base': bool(re.search(r'\n\s*40210000-[0-9a-f]+ : Kernel code', serial)),
            'no_panic': 'Kernel panic' not in serial and 'Internal error' not in serial,
            'result_property': len(words) == 62 and words[:2] == [0x55465331, 1],
            'backing_unchanged': hashlib.sha256(disk.read_bytes()).hexdigest() == disk_hash}
        if len(words) == 62:
            raw = b''.join(x.to_bytes(4, 'big') for x in words)
            (out / (case + '-property.bin')).write_bytes(raw)
            spec = importlib.util.spec_from_file_location('ufs_result', ROOT / 'bin/ipados-ufs-result.py')
            decoder = importlib.util.module_from_spec(spec); spec.loader.exec_module(decoder)
            decoded = decoder.decode(raw, fixture[8 * 4096:136 * 4096])
            (out / (case + '-decoded.json')).write_text(json.dumps(decoded, indent=2) + '\n')
            checks['expected_status'] = words[2] == expected_status
            before, after = words[16:31], words[31:46]
            # CAP, VER, HCE, HCS, base, RSR, DBR, task DBR, IE, CNR, AHIT, IACR, task RSR
            checks['registers_restored'] = all(before[i] == after[i] for i in range(15))
            if case == 'read':
                head = fixture[8 * 4096:9 * 4096]
                tail = fixture[120 * 4096:136 * 4096]
                checks.update({'three_commands_completed': words[3:6] == [1, 3, 3],
                    'host_decoder_comparison': decoded['passed'],
                    'head_full_crc': words[8:11] == [8, 4096, zlib.crc32(head)],
                    'tail_full_64k_crc': words[11:14] == [120, 65536, zlib.crc32(tail)],
                    'head_prefix': b''.join(x.to_bytes(4, 'big') for x in words[46:]) == head[:64]})
            elif case == 'missing-lun':
                checks['failed_before_reads'] = words[3] == 1 and words[4] == 1 and words[9] == words[12] == 0
            else: checks['no_commands'] = words[4:6] == [0, 0]
        result = {'case': case, 'qemu_exit': rc, 'words': [hex(x) for x in words],
                  'checks': checks, 'passed': all(checks.values())}
        (out / (case + '-result.json')).write_text(json.dumps(result, indent=2) + '\n')
        results[case] = result
        print(json.dumps({'case': case, 'checks': checks, 'passed': result['passed']}), flush=True)
        if not result['passed']: break
    summary = {'scope': 'QEMU 10 UFS PCI model + real LOS kernel, EL1; no TB375FC controller access',
        'fixture_sha256': disk_hash, 'cases': results,
        'passed': len(results) == 3 and all(r['passed'] for r in results.values())}
    (out / 'result.json').write_text(json.dumps(summary, indent=2) + '\n')
    return 0 if summary['passed'] else 1

if __name__ == '__main__':
    os.umask(0o077)
    sys.exit(main())
