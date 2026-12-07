#!/usr/bin/env bash
# Host-only QEMU end-to-end check of a stage0 build: QEMU (like LK) loads the
# gzip payload as a Linux Image at 0x40000000 and enters at EL2; stage0 must
# record its property and hand off to the embedded LOS kernel, whose initramfs
# /init reads the property back from /proc/device-tree. Never invokes adb/fastboot.
# Usage: bash bin/ipados-stage0-qemu-check.sh work/artifacts/<stage0-build-dir>
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "$ROOT/work/env.sh"
BUILD="$(cd "${1:?stage0 build directory}" && pwd)"
PAYLOAD="$BUILD/stage0-payload.Image.gz"
test -f "$PAYLOAD"
LOG="$ROOT/work/logs/stage0-qemu-check-$(date -u +%Y%m%dT%H%M%SZ)"
mkdir "$LOG"
clang --target=aarch64-linux-gnu -ffreestanding -fno-builtin -nostdlib -static -O2 \
  -fno-pic -fno-stack-protector -Wall -Werror -fuse-ld=lld \
  "$ROOT/stage0/qemu_init.c" -o "$LOG/init"
python3 - "$LOG" <<'PY'
import sys
log = sys.argv[1]
def ent(name, mode, data=b'', rdev=(0, 0)):
    nb = name.encode() + b'\0'
    h = '070701' + ''.join('%08x' % v for v in
                           [0, mode, 0, 0, 1, 0, len(data), 0, 0, rdev[0], rdev[1], len(nb), 0])
    b = h.encode() + nb
    b += b'\0' * (-len(b) % 4) + data
    return b + b'\0' * (-len(b) % 4)
init = open(log + '/init', 'rb').read()
open(log + '/initramfs.cpio', 'wb').write(
    ent('dev', 0o40755) + ent('dev/console', 0o20600, rdev=(5, 1)) + ent('proc', 0o40755)
    + ent('sys', 0o40755)
    + ent('init', 0o100755, init) + ent('TRAILER!!!', 0))
PY
set +e
timeout 300 qemu-system-aarch64 -M virt,virtualization=on,gic-version=3 -cpu max -smp 1 \
  -m 4096 -nographic -no-reboot -nic none -kernel "$PAYLOAD" -initrd "$LOG/initramfs.cpio" \
  -append 'console=ttyAMA0 earlycon=pl011,0x09000000 rdinit=/init panic=-1' > "$LOG/serial.log" 2>&1
rc=$?
set -e
python3 - "$LOG" "$rc" "$PAYLOAD" <<'PY'
import hashlib, json, re, sys
log, rc, payload = sys.argv[1], int(sys.argv[2]), sys.argv[3]
s = open(log + '/serial.log', 'rb').read().decode('utf-8', 'replace')
m = re.search(r'/proc/device-tree/chosen/tb375fc,stage0: ((?:[0-9a-f]{8} )+)', s)
cells = [int(x, 16) for x in m.group(1).split()] if m else []
names = ['x0', 'x1', 'x2', 'x3', 'CurrentEL', 'SCTLR', 'HCR_EL2', 'CNTFRQ', 'CNTPCT',
         'MIDR', 'MPIDR', 'DAIF', 'CTR', 'ID_AA64MMFR0', 'ID_AA64PFR0', 'stage0_base', 'linux_entry']
words = [(cells[4 + 2 * i] << 32) | cells[5 + 2 * i] for i in range(17)] if len(cells) == 38 else []
diag = {n: hex(v) for n, v in zip(names, words)}
w = dict(zip(names, words))
checks = {
    'qemu_powered_off': rc == 0 and 'reboot: Power down' in s,
    'linux_booted_at_el2': 'CPU: All CPU(s) started at EL2' in s,
    'pkvm_initialized': 'Protected nVHE mode initialized successfully' in s,
    'property_present': len(cells) == 38,
    'property_header': cells[:4] == [0x53304431, 1, 17, 0],
    'entry_el2': w.get('CurrentEL') == 8,
    'entry_args_zero': w.get('x1') == 0 and w.get('x2') == 0 and w.get('x3') == 0,
    'entry_mmu_off': w.get('SCTLR', 1) & 1 == 0,
    # QEMU keeps its own boot stub at 0x40000000 and loads a text_offset=0 Image
    # 2 MiB later; LK on TB375FC loads at 0x40000000. Check the relation, not a constant.
    'load_base_2m_aligned': w.get('stage0_base', 1) % 0x200000 == 0,
    'linux_entered_at_load_base': w.get('linux_entry', 1) == w.get('stage0_base', 0),
    'timer_frequency_nonzero': w.get('CNTFRQ', 0) > 0,
    'no_panic': 'Kernel panic' not in s and 'Internal error' not in s,
}
# QEMU's stub loads the payload at 0x40200000; Linux text starts 64 KiB into the Image.
# Running there (not at +2 MiB, 0x40410000) proves the copy-back relocation happened.
checks['kernel_code_at_load_base'] = bool(re.search(r'\n\s*40210000-[0-9a-f]+ : Kernel code', s))
variant = json.load(open(payload.rsplit('/', 1)[0] + '/result.json')).get('variant', 'record')
if variant == 'reloc':
    # Relocate-only build must boot LOS and must not have touched the FDT.
    keep = ['qemu_powered_off', 'linux_booted_at_el2', 'pkvm_initialized', 'no_panic',
            'kernel_code_at_load_base']
    checks = {k: checks[k] for k in keep}
    checks['property_absent'] = '/proc/device-tree/chosen/tb375fc,stage0: ABSENT' in s
result = {'scope': 'QEMU virt only (-cpu max, EL2 entry); not TB375FC hardware',
          'variant': variant,
          'payload_gz_sha256': hashlib.sha256(open(payload, 'rb').read()).hexdigest(),
          'qemu_exit': rc, 'diag': diag, 'checks': checks, 'passed': all(checks.values())}
open(log + '/result.json', 'w').write(json.dumps(result, indent=2) + '\n')
print(json.dumps(result, indent=2))
if not result['passed']:
    raise SystemExit(1)
PY
printf 'Host-only stage0 QEMU evidence: %s\n' "$LOG"
