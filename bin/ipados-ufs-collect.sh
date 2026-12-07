#!/usr/bin/env bash
# READ-ONLY device collection; no flash/write/reboot. Call after an approved
# ufs-ro experiment. A missing property is an error, never a successful read.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "$ROOT/../bin/common.sh"
need_device
umask 077
OUT="${1:?new host evidence directory}"
mkdir "$OUT"
adb_s exec-out su -c 'cat /proc/device-tree/chosen/tb375fc,ufs-ro' > "$OUT/ufs-property.bin"
adb_s exec-out su -c 'dd if=/dev/block/by-name/misc bs=4096 count=128 2>/dev/null' > "$OUT/misc.bin"
python3 "$ROOT/bin/ipados-ufs-result.py" "$OUT/ufs-property.bin" --misc "$OUT/misc.bin" | tee "$OUT/result.json"
