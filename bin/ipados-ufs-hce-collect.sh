#!/usr/bin/env bash
# Read-only collection after an explicitly approved HCE probe boot.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "$ROOT/../bin/common.sh"
need_device
umask 077
OUT="${1:?new host evidence directory}"
mkdir "$OUT"
adb_s exec-out su -c 'cat /proc/device-tree/chosen/tb375fc,ufs-hce' > "$OUT/ufs-hce-property.bin"
python3 "$ROOT/bin/ipados-ufs-hce-result.py" "$OUT/ufs-hce-property.bin" | tee "$OUT/result.json"
