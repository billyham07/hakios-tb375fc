#!/usr/bin/env bash
# Read-only after an explicitly approved link-probe boot; no writes or reboot.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "$ROOT/../bin/common.sh"
need_device
umask 077
OUT="${1:?new host evidence directory}"
mkdir "$OUT"
adb_s exec-out su -c 'cat /proc/device-tree/chosen/tb375fc,ufs-link' > "$OUT/ufs-link-property.bin"
python3 "$ROOT/bin/ipados-ufs-hce-result.py" "$OUT/ufs-link-property.bin" | tee "$OUT/result.json"
