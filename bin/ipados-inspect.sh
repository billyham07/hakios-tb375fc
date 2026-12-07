#!/usr/bin/env bash
# Read-only TB375FC hardware collection. Never boots, flashes, or writes to the device.
set -euo pipefail
PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "$PROJECT_ROOT/../bin/common.sh"
need_device
umask 077
OUT="$PROJECT_ROOT/work/evidence/$(date -u +%Y%m%dT%H%M%SZ)"
mkdir -p "$OUT"
export OUT SERIAL
python3 - <<'PY'
import hashlib, json, os, pathlib, subprocess
out = pathlib.Path(os.environ['OUT'])
serial = os.environ['SERIAL']
records = []

def collect(name, command, root=False, required=False):
    args = ['adb', '-s', serial, 'exec-out']
    args += ['su', '-c', command] if root else ['sh', '-c', command]
    result = subprocess.run(args, capture_output=True, timeout=60)
    (out / name).write_bytes(result.stdout)
    (out / (name + '.stderr')).write_bytes(result.stderr)
    records.append({'file': name, 'returncode': result.returncode,
                    'bytes': len(result.stdout),
                    'sha256': hashlib.sha256(result.stdout).hexdigest()})
    if required and (result.returncode or not result.stdout):
        raise RuntimeError('Required collection failed: ' + name)

collect('identity.txt', "for k in ro.product.model ro.product.device ro.soc.model ro.soc.manufacturer ro.board.platform ro.hardware ro.build.fingerprint ro.boot.slot_suffix ro.boot.verifiedbootstate ro.boot.flash.locked sys.boot_completed; do printf '%s=' \"$k\"; getprop \"$k\"; done; uname -r; getconf PAGESIZE", required=True)
collect('fdt.dtb', 'cat /sys/firmware/fdt', root=True, required=True)
collect('iomem.txt', 'cat /proc/iomem', root=True)
collect('input.txt', 'cat /proc/bus/input/devices', root=True)
collect('interrupts.txt', 'cat /proc/interrupts', root=True)
collect('modules.txt', 'cat /proc/modules', root=True)
collect('cpuinfo.txt', "grep -E 'processor|CPU implementer|CPU architecture|CPU variant|CPU part|CPU revision|Features' /proc/cpuinfo", root=True)
collect('memory.txt', "grep -E 'MemTotal|MemAvailable' /proc/meminfo")
collect('partitions.txt', 'ls -l /dev/block/by-name', root=True)
collect('storage.txt', 'for d in /sys/block/sd*; do echo "$d"; cat "$d/size" "$d/device/model"; readlink -f "$d/device"; done', root=True)
collect('display.txt', 'wm size; wm density; for p in /sys/class/graphics/fb0/name /sys/class/graphics/fb0/virtual_size /sys/class/graphics/fb0/bits_per_pixel /sys/class/graphics/fb0/stride; do if [ -f "$p" ]; then echo "$p"; cat "$p"; fi; done', root=True)
collect('power-state.txt', "dumpsys power | grep -E 'mWakefulness=|mIsPowered=|mPlugType=|mBatteryLevel=|mScreenOffTimeoutSetting='; settings get system screen_off_timeout")
collect('recovery-image-hashes.txt', 'for p in boot_a init_boot_a vendor_boot_a dtbo_a lk_a; do sha256sum "/dev/block/by-name/$p"; done', root=True)
(out / 'manifest.json').write_text(json.dumps({'mode': 'read-only, no reboot, no device file writes', 'files': records}, indent=2) + '\n')
print(out)
print('Collected', len(records), 'read-only evidence files')
PY
if command -v dtc >/dev/null; then
  dtc -I dtb -O dts -o "$OUT/fdt.dts" "$OUT/fdt.dtb" 2> "$OUT/dtc.log"
  sha256sum "$OUT/fdt.dtb" "$OUT/fdt.dts" > "$OUT/device-tree.sha256"
fi
printf 'Private hardware evidence: %s\n' "$OUT"
