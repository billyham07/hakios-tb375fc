#!/usr/bin/env bash
# Read-only after an explicitly approved cold-read boot; no writes or reboot.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "$ROOT/../bin/common.sh"
need_device
umask 077
OUT="${1:?new evidence directory}"
mkdir "$OUT"
adb_s exec-out su -c 'cat /proc/device-tree/chosen/tb375fc,ufs-read' > "$OUT/read-property.bin"
adb_s exec-out su -c 'cat /dev/block/by-name/misc' > "$OUT/misc-after.bin"
python3 "$ROOT/bin/ipados-ufs-read-result.py" "$OUT/read-property.bin" --misc "$OUT/misc-after.bin" | tee "$OUT/result.json"
