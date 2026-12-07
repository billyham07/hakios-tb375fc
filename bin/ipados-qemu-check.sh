#!/usr/bin/env bash
# Host-only source build and QEMU smoke check. Never invokes adb or fastboot.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="$ROOT/work"
source "$WORK/env.sh"
cd "$WORK/sources/hakios-xnu-kernel"
LOG="$WORK/logs/qemu-check-$(date -u +%Y%m%dT%H%M%SZ)"
mkdir -p "$LOG"
# Keep a source-level fix for mawk; do not alter generated C files.
PATCH="$WORK/patches/0001-makesyscalls-portable-awk.patch"
TREE=xnu-src/xnu-8796.121.2
if git -C "$TREE" apply --reverse --check "$PATCH" 2>/dev/null; then
  : # already applied
else
  git -C "$TREE" apply --check "$PATCH"
  git -C "$TREE" apply "$PATCH"
fi
make qemu_defconfig > "$LOG/config.log" 2>&1
make SHELL=/bin/bash kernel loader-open hello JOBS="${JOBS:-8}" > "$LOG/build.log" 2>&1
# hello_wait keeps PID 1 alive beyond this bounded run (its normal exit panics XNU).
xnuloader/mkpayload.py -o qemu/payload.bin kernel=hakios-kernel ramdisk=userland/hello \
  --cmdline 'cpus=1 hello_wait=120' > "$LOG/payload.log" 2>&1
set +e
qemu/run.sh 40 -nic none > "$LOG/serial.log" 2>&1
rc=$?
set -e
python3 - "$LOG/serial.log" "$rc" <<'PY'
import json, pathlib, sys
p = pathlib.Path(sys.argv[1]); rc = int(sys.argv[2])
s = p.read_bytes().decode('utf-8', errors='replace')
checks = {
    'runner_stopped_at_timeout': rc == 124,
    'xnu_started': 'Darwin Kernel Version 22.5.0' in s,
    'configured_virtual_drivers': '4 drivers built in (.config): virtio_sound virtio_input virtio_net virtio_blk' in s,
    'userspace_hello': 'Hello from user space on Darwin!' in s,
    'pid1_uid0': 'I am process 1, uid 0, console fd 0.' in s,
    'no_panic_observed': 'panic(cpu' not in s and 'Debugger message: panic' not in s,
    'pid1_did_not_exit': 'pid 1 exited' not in s,
}
result = {'scope': 'QEMU only; not TB375FC or iPadOS validation', 'duration_limit_seconds': 40,
          'runner_exit': rc, 'checks': checks, 'passed': all(checks.values())}
(p.parent / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
print(json.dumps(result, indent=2))
if not result['passed']: raise SystemExit(1)
PY
sha256sum hakios-kernel xnuloader/loader.efi userland/hello qemu/payload.bin > "$LOG/SHA256SUMS"
printf 'Host-only verification evidence: %s\n' "$LOG"
